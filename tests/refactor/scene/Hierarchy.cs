using System;
using System.Numerics;
using System.Text.RegularExpressions;
using Nova.Gameplay;
using Nova.Language;
using static Lifecycle;

internal static class Hierarchy
{
    private sealed class Player : Behaviour
    {
        internal readonly GameObject2D Image = new(1);
        internal int HiddenUpdates, Updates, Destroyed;

        protected override void Update(float dt)
        {
            ++Updates;
            if (!Image.Visible) ++HiddenUpdates;
            Transform.Position += new Vector2(dt, 0);
            Image.X = Transform.Position.X;
        }

        protected override void OnDestroy() => ++Destroyed;
    }

    private sealed class Game : SceneGame2D
    {
        internal readonly Player Hero;
        internal Exception? StopError;
        internal int Stops;

        public Game() => Hero = DefaultWorld.Create("player").AddComponent<Player>();

        // Exercise the same simulation without synthesizing a native frame or submitting graphics.
        internal void Step(float dt)
        {
            try { DefaultWorld.Advance(dt); }
            finally { DefaultWorld.EndFrame(); }
        }

        public override void Update(ref GameFrame frame)
        {
            Step(frame.ElapsedNs * 1e-9f);
            frame.Draw(0, 0, 0, 1, 1);
            Hero.Image.Draw(ref frame);
        }

        protected override void OnStop(Session session)
        {
            ++Stops;
            if (StopError != null) throw StopError;
        }
    }

    private static InvalidOperationException Reject(Action call)
    {
        try { call(); }
        catch (InvalidOperationException error) { return error; }
        throw new InvalidOperationException("Expected an invalid operation");
    }

    private static int Games()
    {
        var game = new Game();
        var preview = new Game();
        World main = game.DefaultWorld, other = preview.DefaultWorld;
        Player hero = game.Hero, model = preview.Hero;
        Check(main != other && main.Find(hero.GameObject.Id) == hero.GameObject &&
              other.Find(model.GameObject.Id) == model.GameObject, "Games share a default world");
        game.Step(0.25f);
        hero.Image.Visible = false;
        game.Step(0.25f);
        game.Step(0.25f);
        Check(!hero.Image.Visible && hero.HiddenUpdates == 2 && hero.IsAlive && hero.GameObject.ActiveInHierarchy &&
              hero.GameObject.GetComponent<Player>() == hero, "Hiding suspended or replaced gameplay");
        Check(model.Updates == 0 && model.Transform.Position == Vector2.Zero, "Advanced an unrelated game");
        preview.Step(0.5f);
        main.EndFrame();
        Check(hero.Updates == 3 && hero.Image.X == 0.75f && model.Updates == 1 && model.Image.X == 0.5f,
              "Paused game advanced or preview stalled");
        hero.Image.Visible = true;
        game.Step(0.25f);
        Check(hero.Image.X == 1 && hero.Updates == 4 && hero.HiddenUpdates == 2 &&
              hero.Transform == hero.GameObject.Transform, "Reappearance lost state");

        var failure = new Exception("game stop");
        game.StopError = failure;
        bool reported = false;
        try { game.Stop(default); }
        catch (Exception error) when (ReferenceEquals(error, failure)) { reported = true; }
        Check(reported && game.Stops == 1 && hero.Destroyed == 1 && !hero.IsAlive,
              "Stop failure masked an error or skipped cleanup");
        Check(Reject(() => main.Advance(1)) is ObjectDisposedException, "Stopped world still usable");
        preview.Step(0.25f);
        Check(model.IsAlive && model.Updates == 2 && model.Image.X == 0.75f, "Peer stop damaged preview");
        preview.Stop(default);
        Check(preview.Stops == 1 && model.Destroyed == 1 && !model.IsAlive, "Preview stop incomplete");
        return hero.HiddenUpdates;
    }

    private static void Parents()
    {
        using var world = new World();
        GameObject root = world.Create("root", active: false);
        GameObject branch = world.Create("branch");
        GameObject leaf = world.Create("leaf");
        branch.Transform.SetParent(root.Transform);
        leaf.Transform.SetParent(branch.Transform);
        Witness child = leaf.AddComponent<Witness>();
        leaf.SetActive(false);
        leaf.SetActive(true);
        world.Advance(0.125f);
        Check(leaf.ActiveSelf && !leaf.ActiveInHierarchy && !branch.ActiveInHierarchy,
              "Child bypassed an inactive ancestor");
        child.Expect("");
        root.SetActive(true);
        child.Expect("Awake OnEnable");
        world.Advance(0.25f);
        child.Expect("Start Update");
        root.SetActive(false);
        branch.SetActive(false);
        root.SetActive(true);
        world.Advance(0.125f);
        child.Expect("OnDisable");
        Check(!branch.ActiveSelf && !leaf.ActiveInHierarchy, "Parent activation overwrote child preference");

        leaf.Transform.SetParent(root.Transform);
        child.Expect("OnEnable");
        world.Advance(0.5f);
        child.Expect("Update");
        leaf.Transform.SetParent(branch.Transform);
        child.Expect("OnDisable");
        branch.SetActive(true);
        child.Expect("OnEnable");
        Check(child.Steps is [0.25f, 0.5f], "Inactive hierarchy received updates");

        Witness parent = branch.AddComponent<Witness>();
        Witness detached = world.Create("detached").AddComponent<Witness>();
        detached.Transform.SetParent(root.Transform);
        detached.Transform.SetParent(null);
        parent.During = stage =>
        {
            if (stage == "OnDisable")
                Check(!root.IsAlive && !branch.IsAlive && !leaf.IsAlive, "Partially retired subtree");
        };
        root.Destroy();
        Check(world.Count == 1 && detached.IsAlive && world.Find(detached.GameObject.Id) == detached.GameObject,
              "Destroyed detached object or leaked subtree");
        Expired(world, leaf, child);
        Expired(world, branch, parent);
        child.Expect("OnDisable");
        parent.Expect("Awake OnEnable OnDisable");
        world.EndFrame();
        child.Expect("OnDestroy");
        parent.Expect("OnDestroy");
        world.Advance(0.125f);
        detached.Expect("Awake OnEnable Start Update");
    }

    private static int Queries()
    {
        using var world = new World();
        GameObject actor = world.Create("hero");
        Check(actor.GetComponent<Player>() is null && !actor.TryGetComponent<Player>(out var missing) &&
              missing is null && actor.GetComponents<Player>().Length == 0, "Missing component treated as present");
        Reject(() => actor.GetRequiredComponent<Player>());
        Player unique = actor.AddComponent<Player>();
        Reject(() => actor.AddComponent<Player>());
        Check(actor.GetRequiredComponent<Player>() == unique, "Duplicate attachment replaced the original");
        Witness stale = actor.AddComponent<Witness>();
        Witness live = actor.AddComponent<Witness>();
        var all = actor.GetComponents<Witness>();
        Check(stale.Id != live.Id && all.Length == 2 && Array.IndexOf(all, stale) >= 0 &&
              Array.IndexOf(all, live) >= 0, "Ambiguous set lost identity");
        int ambiguities = 0;
        foreach (Action query in new Action[] { () => actor.GetComponent<Witness>(),
                     () => actor.TryGetComponent<Witness>(out _), () => actor.GetRequiredComponent<Witness>() })
        {
            string message = Reject(query).Message;
            foreach (Witness match in all)
                Check(Regex.IsMatch(message, $@"(?<!\d){match.Id}(?!\d)"), $"Missing candidate id in {message}");
            ++ambiguities;
        }

        world.Advance(0.25f);
        stale.Expect("Awake OnEnable Start Update");
        live.Expect("Awake OnEnable Start Update");
        stale.Destroy();
        stale.Destroy();
        Check(!stale.IsAlive && live.IsAlive && actor.IsAlive && actor.GetComponent<Witness>() == live &&
              actor.GetRequiredComponent<Witness>() == live && actor.TryGetComponent<Witness>(out var found) &&
              found == live && actor.GetComponents<Witness>() is [var only] && only == live,
              "Removed component still visible or sibling damaged");
        Reject(() => stale.Enabled = false);
        Reject(() => stale.Transform.Position = new Vector2(42, 17));
        stale.Expect("OnDisable");
        world.Advance(0.5f);
        live.Expect("Update");
        stale.Expect("");
        world.EndFrame();
        stale.Expect("OnDestroy");
        Witness replacement = actor.AddComponent<Witness>();
        Check(replacement.Id != stale.Id && replacement.Id != live.Id, "Reused component identity");
        stale.Destroy();
        Reject(() => stale.Enabled = false);
        world.Advance(0.75f);
        world.EndFrame();
        live.Expect("Update");
        replacement.Expect("Awake OnEnable Start Update");
        stale.Expect("");
        return ambiguities;
    }

    [AllowMultiple]
    private sealed class EqualComponent : Behaviour
    {
        internal int Destroyed;
        public override bool Equals(object? other) => other is EqualComponent;
        public override int GetHashCode() => 0;
        protected override void OnDestroy() => ++Destroyed;
    }

    private static void EqualSiblings()
    {
        using var world = new World();
        GameObject owner = world.Create("owner");
        EqualComponent first = owner.AddComponent<EqualComponent>();
        EqualComponent second = owner.AddComponent<EqualComponent>();
        Check(first.Equals(second) && !ReferenceEquals(first, second) && first.Id != second.Id,
              "Expected two equal components with distinct identities");
        second.Destroy();
        EqualComponent found = owner.GetRequiredComponent<EqualComponent>();
        world.EndFrame();
        Check(ReferenceEquals(found, first) && found.IsAlive && !second.IsAlive &&
              first.Destroyed == 0 && second.Destroyed == 1,
              $"Removed {second.Id}, expected live sibling {first.Id}, found {found.Id} alive={found.IsAlive}");
    }

    public static void Run()
    {
        int hidden = Games();
        Parents();
        int ambiguous = Queries();
        EqualSiblings();
        Console.WriteLine($"Hierarchy hiddenUpdates={hidden} worlds=2 ambiguous={ambiguous}");
    }
}
