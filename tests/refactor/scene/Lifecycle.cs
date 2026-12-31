using System;
using System.Collections.Generic;
using Nova.Gameplay;

internal static class Lifecycle
{
    // Observe only public game callbacks. Record the side effect before any injected action.
    [AllowMultiple]
    internal sealed class Witness : Behaviour
    {
        private readonly List<string> events = new();
        internal readonly List<float> Steps = new();
        internal Action<string>? During;

        private void Record(string stage)
        {
            events.Add(stage);
            During?.Invoke(stage);
        }

        protected override void Awake() => Record(nameof(Awake));
        protected override void OnEnable() => Record(nameof(OnEnable));
        protected override void Start() => Record(nameof(Start));
        protected override void Update(float dt)
        {
            Steps.Add(dt);
            Record(nameof(Update));
        }
        protected override void OnDisable() => Record(nameof(OnDisable));
        protected override void OnDestroy() => Record(nameof(OnDestroy));

        internal void Expect(string expected)
        {
            string actual = string.Join(" ", events);
            Check(actual == expected, $"Expected [{expected}], received [{actual}]");
            events.Clear();
        }
    }

    internal static void Check(bool condition, string message)
    {
        if (!condition) throw new InvalidOperationException(message);
    }

    private static void Reject(Action write)
    {
        try { write(); }
        catch (InvalidOperationException) { return; }
        throw new InvalidOperationException("Write through expired reference succeeded");
    }

    internal static void Expired(World world, GameObject obj, Witness component)
    {
        Check(!obj.IsAlive && !component.IsAlive && !obj.ActiveInHierarchy, "Expired object still active");
        Check(world.Find(obj.Id) is null, "Expired identity still resolves");
        Check(obj.GetComponent<Witness>() is null && obj.GetComponents<Witness>().Length == 0 &&
              !obj.TryGetComponent<Witness>(out _), "Expired object returned a component");
        Reject(() => obj.SetActive(true));
        Reject(() => obj.AddComponent<Witness>());
        Reject(() => component.Enabled = false);
    }

    private static int Activation()
    {
        using var world = new World();
        GameObject actor = world.Create("actor", obj =>
        {
            Check(obj.World == world && obj.IsAlive && !obj.ActiveSelf && !obj.ActiveInHierarchy,
                  "Wrong candidate state");
            Check(world.Count == 0 && world.Find(obj.Id) is null, "Published before configuration");
            Witness w = obj.AddComponent<Witness>();
            w.Enabled = false;
            w.During = stage =>
            {
                if (stage == "Awake")
                    Check(world.Find(obj.Id) == obj && obj.GetRequiredComponent<Witness>() == w,
                          "Awake observed an incomplete object");
            };
        }, active: false);
        Witness component = actor.GetRequiredComponent<Witness>();
        Check(world.Count == 1 && world.Find(actor.Id) == actor && component.GameObject == actor,
              "Inactive object missing after publication");
        world.Advance(0.125f);
        component.Expect("");
        actor.SetActive(true);
        component.Expect("Awake");
        component.Enabled = true;
        component.Enabled = true;
        actor.SetActive(true);
        component.Expect("OnEnable");
        component.Enabled = false;
        component.Enabled = false;
        world.Advance(0.125f);
        component.Expect("OnDisable");
        component.Enabled = true;
        world.Advance(0.25f);
        component.Expect("OnEnable Start Update");

        actor.SetActive(false);
        component.Enabled = false;
        component.Enabled = true;
        world.Advance(0.125f);
        component.Expect("OnDisable");
        actor.SetActive(true);
        component.Expect("OnEnable");
        world.Advance(0.5f);
        world.Advance(0.75f);
        component.Expect("Update Update");
        Check(component.Steps is [0.25f, 0.5f, 0.75f], "Disabled step or incorrect delta");
        Check(actor.GetComponent<Witness>() == component && component.IsAlive, "Lost component identity");
        component.Enabled = false;
        component.Expect("OnDisable");
        actor.Destroy();
        actor.Destroy();
        component.Expect("");
        Expired(world, actor, component);
        world.EndFrame();
        component.Expect("OnDestroy");
        return component.Steps.Count;
    }

    private static void AddedDuringStep()
    {
        using var world = new World();
        GameObject actor = world.Create("spawner");
        Witness spawner = actor.AddComponent<Witness>();
        Witness sibling = null!, child = null!;
        spawner.During = stage =>
        {
            if (stage != "Update") return;
            spawner.During = null;
            sibling = actor.AddComponent<Witness>();
            world.Create("spawned", obj => child = obj.AddComponent<Witness>());
        };
        world.Advance(0.25f);
        spawner.Expect("Awake OnEnable Start Update");
        sibling.Expect("Awake OnEnable");
        child.Expect("Awake OnEnable");
        Check(world.Count == 2 && actor.GetComponents<Witness>().Length == 2, "New components missing");
        // Two simulation steps within one application frame.
        world.Advance(0.5f);
        spawner.Expect("Update");
        sibling.Expect("Start Update");
        child.Expect("Start Update");
        Check(sibling.Steps is [0.5f] && child.Steps is [0.5f], "Wrong first simulation step");
        world.EndFrame();
    }

    private static void DestroyDuringStep()
    {
        using var world = new World();
        Witness first = world.Create("actor").AddComponent<Witness>();
        Witness second = world.Create("actor").AddComponent<Witness>();
        world.Advance(0.125f);
        first.Expect("Awake OnEnable Start Update");
        second.Expect("Awake OnEnable Start Update");

        // Whichever runs first must be allowed to return. The other update must not start.
        Witness? running = null;
        bool returned = false;
        void Remove(Witness self, Witness other, string stage)
        {
            if (stage == "OnDisable") Check(returned, "Reentrant OnDisable");
            if (stage != "Update") return;
            Check(running is null, "Dispatched update after Destroy");
            running = self;
            other.GameObject.Destroy();
            self.GameObject.Destroy();
            self.GameObject.Destroy();
            Check(world.Count == 0, "Destroy left objects in Count");
            Expired(world, self.GameObject, self);
            Expired(world, other.GameObject, other);
            returned = true;
        }
        first.During = stage => Remove(first, second, stage);
        second.During = stage => Remove(second, first, stage);
        world.Advance(0.25f);
        Check(returned, "Destroy interrupted the active callback");
        Witness skipped = running == first ? second : first;
        running!.Expect("Update OnDisable");
        skipped.Expect("OnDisable");
        world.Advance(0.5f);
        first.Expect("");
        second.Expect("");
        world.EndFrame();
        first.Expect("OnDestroy");
        second.Expect("OnDestroy");
        GameObject replacement = world.Create("actor");
        Witness live = replacement.AddComponent<Witness>();
        Expired(world, first.GameObject, first);
        Expired(world, second.GameObject, second);
        first.GameObject.Destroy();
        second.GameObject.Destroy();
        world.Advance(0.75f);
        world.EndFrame();
        Check(world.Count == 1 && world.Find(replacement.Id) == replacement && live.IsAlive,
              "Old references damaged the replacement");
        live.Expect("Awake OnEnable Start Update");
        first.Expect("");
        second.Expect("");
    }

    private static void ShortLived()
    {
        using var world = new World();
        Witness actor = world.Create("actor").AddComponent<Witness>();
        Witness transient = null!;
        actor.During = stage =>
        {
            if (stage != "Start") return;
            transient = world.Create("transient").AddComponent<Witness>();
            transient.GameObject.Destroy();
            actor.GameObject.Destroy();
        };
        world.Advance(0.25f);
        actor.Expect("Awake OnEnable Start OnDisable");
        transient.Expect("");
        Expired(world, transient.GameObject, transient);
        world.EndFrame();
        actor.Expect("OnDestroy");
        transient.Expect("OnDestroy");
        world.Advance(0.5f);
        world.EndFrame();
        actor.Expect("");
        transient.Expect("");
    }

    private static void PausedExit()
    {
        var world = new World();
        Witness dormant = world.Create("dormant", active: false).AddComponent<Witness>();
        Witness queued = world.Create("queued").AddComponent<Witness>();
        Witness live = world.Create("live").AddComponent<Witness>();
        dormant.GameObject.Destroy();
        dormant.Expect("");
        world.EndFrame();
        world.EndFrame();
        dormant.Expect("OnDestroy");
        queued.GameObject.Destroy();
        queued.Expect("Awake OnEnable OnDisable");
        live.Expect("Awake OnEnable");
        world.Dispose();
        queued.Expect("OnDestroy");
        live.Expect("OnDisable OnDestroy");
        dormant.Expect("");
        Check(!queued.IsAlive && !live.IsAlive, "Dispose left live components");
    }

    public static void Run()
    {
        int updates = Activation();
        AddedDuringStep();
        DestroyDuringStep();
        ShortLived();
        PausedExit();
        Console.WriteLine($"Lifecycle activationUpdates={updates} add=next-step destroy=deferred paused=drained");
    }
}
