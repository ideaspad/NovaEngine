#nullable enable

using System;
using System.Collections.Generic;
using System.Linq;
using System.Numerics;
using System.Reflection;
using Nova.Assets;
using Nova.Gameplay;

namespace RoomGame;

internal static class Failures
{
    private enum Route { Replace, Additive, Spawn }
    private enum Fault { Constructor, Bind, Initialize, Verify, None }

    private sealed class ConstructorFailure : Exception { }
    private sealed class Broken : Component
    {
        public Broken() => throw new ConstructorFailure();
    }

    private sealed class Trace : Behaviour
    {
        internal readonly List<string> Calls = new();
        internal Action<string>? During;

        private void Record(string stage)
        {
            Calls.Add(stage);
            During?.Invoke(stage);
        }

        protected override void Awake() => Record(nameof(Awake));
        protected override void OnEnable() => Record(nameof(OnEnable));
        protected override void Start() => Record(nameof(Start));
        protected override void Update(float dt) => Record(nameof(Update));
        protected override void OnDisable() => Record(nameof(OnDisable));
        protected override void OnDestroy() => Record(nameof(OnDestroy));
    }

    private static void Check(bool ok, string step)
    {
        if (!ok) throw new InvalidOperationException(step);
    }

    private static void Reject(Action write)
    {
        try { write(); }
        catch (InvalidOperationException) { return; }
        throw new InvalidOperationException("Write escaped the construction boundary");
    }

    private static void Operate(GameObject[] nodes, int rooms)
    {
        var switches = nodes.SelectMany(obj => obj.GetComponents<Switch>()).ToArray();
        var doors = nodes.SelectMany(obj => obj.GetComponents<Door>()).ToArray();
        Check(switches.Length == rooms && doors.Length == rooms, "Room lost a door or switch");
        foreach (var control in switches)
        {
            var target = control.Target ?? throw new InvalidOperationException("Unbound switch");
            Check(doors.Contains(target) && target.Awakes == 1 && control.Awakes == 1 &&
                  target.GameObject.Source!.Placements == control.GameObject.Source!.Placements,
                  "Switch no longer resolves to its own room");
            var previous = doors.Select(d => (d.IsOpen, d.Toggles)).ToArray();
            control.Press();
            for (int i = 0; i < doors.Length; ++i)
            {
                var (open, count) = previous[i];
                bool selected = doors[i] == target;
                Check(doors[i].IsOpen == (selected ? !open : open) && doors[i].Toggles == count + (selected ? 1 : 0),
                      "Switch changed the wrong door or replayed a press");
            }
        }
    }

    private static void BeforePublish(AssetGraph graph, string pair, string room, Route route)
    {
        using var world = new World();
        var scenes = world.Scenes;
        var definition = SceneAssets.Scene(graph, pair, Bindings.Configure, Bindings.Bind, () => { });
        var main = scenes.LoadScene(definition);
        var side = scenes.LoadScene(definition, LoadSceneMode.Additive);
        var first = main.Objects.ToArray();
        var second = side.Objects.ToArray();
        var original = first.Concat(second).ToArray();
        var observers = new[] { first[0].AddComponent<Trace>(), second[0].AddComponent<Trace>() };
        var abandoned = new List<Trace>();
        int rooms = route == Route.Spawn ? 1 : 2;
        int advances = 0;

        void CheckOriginal()
        {
            Check(scenes.Main == main && scenes.Loaded.Count == 2 && scenes.Loaded.Contains(main) &&
                  scenes.Loaded.Contains(side) && main.IsLoaded && side.IsLoaded &&
                  main.Objects.SequenceEqual(first) && side.Objects.SequenceEqual(second) &&
                  world.Count == original.Length && original.All(o => o.IsAlive && o.ActiveInHierarchy &&
                  world.Find(o.Id) == o), $"{route}: old scenes changed during preparation");
        }

        foreach (var fault in Enum.GetValues<Fault>())
        {
            string step = $"{route}/{fault}";
            var failure = new Exception(step);
            var probes = new List<Trace>();
            GameObject[] pending = [];
            SceneNode retained = null!;
            var spawnPoint = new Vector2(7, 11);
            int switches = 0, bound = 0, connections = 0, initialized = 0, verified = 0;

            void Private()
            {
                CheckOriginal();
                Check(pending.Length != 0 && pending.All(o => o.IsAlive && !o.ActiveInHierarchy &&
                      world.Find(o.Id) == null && o.Scene is Scene owner && owner.IsLoaded == (route == Route.Spawn) &&
                      !owner.Objects.Contains(o) && !owner.Roots.Contains(o)) &&
                      probes.All(p => p.Calls.Count == 0), $"{step}: candidate visible before publication");
            }

            void Configure(SceneNode node)
            {
                if (probes.Count == 0)
                {
                    retained = node;
                    pending = node.Candidates.ToArray();
                }
                Private();
                Check(bound == 0, $"{step}: construction after binding");
                Bindings.Configure(node);
                probes.Add(node.GameObject.AddComponent<Trace>());
                // In the pair scene the first room is ready when the second switch fails.
                if (node.GameObject.GetComponent<Switch>() != null && ++switches == rooms && fault == Fault.Constructor)
                    node.GameObject.AddComponent<Broken>();
            }

            void Bind(SceneNode node)
            {
                Private();
                Check(probes.Count == pending.Length && initialized == 0, $"{step}: bad binding order");
                Bindings.Bind(node);
                ++bound;
                if (node.GameObject.GetComponent<Switch>() is not Switch control) return;
                Check(control.Target is { Awakes: 0 } && control.Awakes == 0, $"{step}: early activation");
                if (++connections == rooms && fault == Fault.Bind) throw failure;
            }

            void Initialize(IReadOnlyList<GameObject> roots)
            {
                Private();
                Check(++initialized == 1 && bound == pending.Length && connections == rooms &&
                      roots.Count == rooms && roots.All(o => pending.Contains(o) && o.Transform.Parent == null),
                      $"{step}: incomplete initialization");
                Reject(() => first[0].SetActive(false));
                Reject(() => world.Create("nested"));
                roots[0].Transform.LocalPosition = spawnPoint;
                if (fault == Fault.Initialize) throw failure;
            }

            void Verify()
            {
                Private();
                Check(initialized == 1 && ++verified == 1 && pending[0].Transform.Position == spawnPoint,
                      $"{step}: verification did not see initialization");
                Reject(() => pending[0].SetActive(false));
                if (fault == Fault.Verify) throw failure;
            }

            bool rejected = false;
            try
            {
                if (route == Route.Spawn)
                    main.Instantiate(SceneAssets.Prefab(graph, room, Configure, Bind, Verify), root => Initialize([root]));
                else
                    scenes.LoadScene(SceneAssets.Scene(graph, pair, Configure, Bind, Verify),
                        route == Route.Replace ? LoadSceneMode.Single : LoadSceneMode.Additive, Initialize);
            }
            catch (Exception ex) when (ReferenceEquals(ex, failure) || (fault == Fault.Constructor &&
                  ex is ConstructorFailure or TargetInvocationException { InnerException: ConstructorFailure }))
            {
                rejected = true;
            }
            Check(rejected == (fault != Fault.None), $"{step}: missing failure");
            Check(retained.Candidates.Count == 0, $"{step}: retained the private resolver");
            Reject(() => retained.Require(retained.Source.LocalId));
            if (rejected)
            {
                CheckOriginal();
                foreach (var obj in pending)
                {
                    Check(!obj.IsAlive && !obj.ActiveInHierarchy && world.Find(obj.Id) == null,
                          $"{step}: live abandoned candidate");
                    Reject(() => obj.SetActive(true));
                }
                abandoned.AddRange(probes);
                Operate(first, 2);
            }
            else
            {
                var owner = pending[0].Scene!;
                Check(verified == 1 && pending[0].Transform.Position == spawnPoint &&
                      owner.IsLoaded && scenes.Loaded.Contains(owner) &&
                      scenes.Main == (route == Route.Replace ? owner : main) &&
                      (owner == main) == (route == Route.Spawn) &&
                      scenes.Loaded.Count == (route == Route.Additive ? 3 : 2) &&
                      world.Count == original.Length + pending.Length - (route == Route.Replace ? first.Length : 0) &&
                      pending.All(o => o.Scene == owner && owner.Objects.Contains(o) && world.Find(o.Id) == o),
                      $"{step}: retry did not publish exactly one batch");
                Operate(pending, rooms);
            }
            Operate(second, 2);
            world.Advance(0.125f);
            world.EndFrame();
            Check(abandoned.All(p => !p.IsAlive && p.Calls.Count == 0), $"{step}: abandoned callback");
            if (rejected)
            {
                CheckOriginal();
                ++advances;
                Check(observers.All(p => p.Calls.Count == 3 + advances &&
                      p.Calls.Take(3).SequenceEqual(["Awake", "OnEnable", "Start"]) &&
                      p.Calls.Skip(3).All(c => c == "Update")), $"{step}: original callbacks changed");
            }
            else Check(probes.All(p => p.Calls is ["Awake", "OnEnable", "Start", "Update"]),
                       $"{step}: incomplete activation on retry");
        }
    }

    private static LifecycleException Report(Action action, int count)
    {
        try { action(); }
        catch (LifecycleException report)
        {
            Check(report.Failures.Count == count && report.InnerExceptions.Count == count, "Lost callback failure");
            return report;
        }
        throw new InvalidOperationException("Swallowed a published callback failure");
    }

    private static void AfterPublish(AssetGraph graph, string pair)
    {
        using var world = new World();
        var scenes = world.Scenes;
        var definition = SceneAssets.Scene(graph, pair, Bindings.Configure, Bindings.Bind, () => { });
        Scene old = scenes.LoadScene(definition);
        var prior = old.Objects.ToArray();
        var retiring = prior[0].AddComponent<Trace>();
        var sibling = prior[^1].AddComponent<Trace>();
        var failure = new Exception("published callback");
        GameObject[] next = [];
        Trace awake = null!, enable = null!;

        void Published()
        {
            Check(!old.IsLoaded && prior.All(o => !o.IsAlive && world.Find(o.Id) == null) &&
                  scenes.Main is { IsLoaded: true } main && scenes.Loaded.Count == 1 && main != old &&
                  main.InstanceId != old.InstanceId && next.Length == prior.Length && world.Count == next.Length &&
                  next.All(o => o.Scene == main && o.ActiveInHierarchy && world.Find(o.Id) == o),
                  "Callback observed a partial scene replacement");
        }

        void Fail()
        {
            Published();
            throw failure;
        }

        // Keep the entire private batch, including descendants outside the root list.
        var replacement = SceneAssets.Scene(graph, pair, node =>
        {
            if (next.Length == 0) next = node.Candidates.ToArray();
            Bindings.Configure(node);
        }, Bindings.Bind, () => { });
        retiring.During = _ => Fail();
        var report = Report(() => scenes.LoadScene(replacement, configure: roots =>
        {
            awake = roots[0].AddComponent<Trace>();
            enable = roots[1].AddComponent<Trace>();
            awake.During = stage => { if (stage == "Awake") Fail(); };
            enable.During = stage => { if (stage == "OnEnable") Fail(); };
        }), 3);
        void Expect(LifecycleException errors, string stage, Trace source) =>
            Check(errors.Failures.Count(f => f.Stage == stage && f.ObjectId == source.GameObject.Id &&
                  f.ComponentId == source.Id && ReferenceEquals(f.Error, failure)) == 1,
                  $"Incorrect callback origin for {stage}");
        Expect(report, "OnDisable", retiring);
        Expect(report, "Awake", awake);
        Expect(report, "OnEnable", enable);
        Published();
        Check(retiring.Calls is ["Awake", "OnEnable", "OnDisable"], "Premature destroy");
        Operate(next, 2);
        Expect(Report(world.EndFrame, 1), "OnDestroy", retiring);
        world.EndFrame();
        world.Advance(0.125f);
        world.EndFrame();
        Check(new[] { retiring, sibling }.All(p => p.Calls is ["Awake", "OnEnable", "OnDisable", "OnDestroy"]) &&
              new[] { awake, enable }.All(p => p.Calls is ["Awake", "OnEnable", "Start", "Update"]),
              "Callback replay or incomplete cleanup after publication");
        Published();
    }

    public static void Run(AssetGraph graph, string sceneGuid, string prefabGuid)
    {
        foreach (var route in Enum.GetValues<Route>()) BeforePublish(graph, sceneGuid, prefabGuid, route);
        AfterPublish(graph, sceneGuid);
        Console.WriteLine("Failures routes=3 rejected=12 recovered=3 publishedErrors=4");
    }
}
