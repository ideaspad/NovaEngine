#nullable enable

using System;
using System.Linq;
using System.Numerics;
using Nova.Gameplay;

namespace RoomGame;

internal static class Ownership
{
    private sealed class Driver : Behaviour
    {
        internal int Awakes, Starts, Enables, Disables, Updates, Moves, Destroys;
        internal Vector2 Input;
        protected override void Awake() => Awakes++;
        protected override void Start() => Starts++;
        protected override void OnEnable() => Enables++;
        protected override void OnDisable() => Disables++;
        protected override void OnDestroy() => Destroys++;

        protected override void Update(float dt)
        {
            Updates++;
            if (Input == Vector2.Zero) return;
            Transform.Position += Input * dt;
            Input = Vector2.Zero;
            Moves++;
        }
    }

    private sealed class Observer : Behaviour
    {
        internal int Disables, Destroys;
        internal Action? DuringDisable;
        protected override void OnDisable()
        {
            Disables++;
            DuringDisable?.Invoke();
        }
        protected override void OnDestroy() => Destroys++;
    }

    private static void Check(bool test, string message)
    {
        if (!test) throw new InvalidOperationException(message);
    }

    private static void Reject(Action change)
    {
        try { change(); }
        catch (InvalidOperationException) { return; }
        throw new InvalidOperationException("Unexpected mutation of a retired object or busy world");
    }

    private static int Ride(bool unload)
    {
        using var world = new World();
        var scenes = world.Scenes;
        var town = new SceneDefinition("c400000000000021", builder =>
        {
            var cart = builder.Create("Cart");
            builder.Create("Seat", cart).Transform.LocalPosition = new(1, 3);
        }, () => { });
        var parcel = new Prefab("c400000000000022", builder => builder.Create("Parcel"), () => { });
        var room = scenes.LoadScene(town);
        var other = scenes.LoadScene(town, LoadSceneMode.Additive);
        var cart = room.Roots.Single();
        var seat = room.Objects.Single(obj => obj != cart);
        var spare = other.Roots.Single();
        var player = world.Create("Player");
        var driver = player.AddComponent<Driver>();
        var playerId = player.Id;
        var driverId = driver.Id;
        var bag = room.Instantiate(parcel);
        var flag = other.Instantiate(parcel);
        var remote = room.Instantiate(parcel);
        var targets = new[] { cart, seat, bag, remote };
        var events = targets.Select(obj => obj.AddComponent<Observer>()).ToArray();

        // Room -> World -> Room -> second instance. One more room-owned
        // object rides the second cart, outside the first cart's subtree.
        player.Transform.LocalMatrix = new(1, 1, 4, 0, 2, -2);
        player.Transform.SetParent(seat.Transform, false);
        bag.Transform.LocalPosition = new(2, 1);
        bag.Transform.SetParent(player.Transform, false);
        flag.Transform.LocalPosition = new(1, 1);
        flag.Transform.SetParent(bag.Transform, false);
        spare.Transform.LocalPosition = new(-40, 16);
        remote.Transform.SetParent(spare.Transform, false);
        cart.Transform.LocalMatrix = unload ? new(2, 1, 10, 4, 2, -8) : new(2, 1, 10, 0, -1, -8);
        // Hand-computed results cover a singular basis and a reflected shear.
        Affine2D pose = unload ? new(2, 4, 21, 4, 8, 14) : new(2, 4, 21, 0, -2, -9);
        Affine2D tip = unload ? new(2, 4, 35, 4, 8, 42) : new(2, 4, 35, 0, -2, -13);
        Check(player.Transform.WorldMatrix.Equals(pose) && flag.Transform.WorldMatrix.Equals(tip) &&
              player.Scene == null && room.Objects.Count == 4 && other.Objects.Count == 3 &&
              room.InstanceId != other.InstanceId, "Riding changed the owner or lost the cart motion");
        world.Advance(0.25f);
        world.EndFrame();
        if (unload)
        {
            cart.SetActive(false);
            Check(!player.ActiveInHierarchy && !flag.ActiveInHierarchy && driver.Disables == 1 &&
                  remote.ActiveInHierarchy, "Parent activity did not follow the spatial links");
        }

        void CheckCut()
        {
            Check(player.IsAlive && player.ActiveInHierarchy && player.Scene == null && player.Id == playerId &&
                  world.Find(playerId) == player && player.GetRequiredComponent<Driver>() == driver &&
                  driver.IsAlive && driver.Enabled && driver.Id == driverId &&
                  player.Transform.Parent == null && player.Transform.WorldMatrix.Equals(pose) &&
                  player.Transform.LocalMatrix.Equals(pose), "Player identity, activity or pose lost at detachment");
            Check(!cart.IsAlive && !seat.IsAlive && world.Find(cart.Id) == null && world.Find(seat.Id) == null &&
                  room.IsLoaded == !unload &&
                  scenes.Main == (unload ? null : room) && scenes.Loaded.Contains(room) == !unload &&
                  other.IsLoaded && !other.CancellationToken.IsCancellationRequested &&
                  other.Objects.Contains(flag) && flag.IsAlive && flag.ActiveInHierarchy &&
                  flag.Transform.WorldMatrix.Equals(tip), "Scene ownership leaked across a cut");
            if (unload)
                Check(world.Count == 4 && !bag.IsAlive && !remote.IsAlive &&
                      world.Find(bag.Id) == null && world.Find(remote.Id) == null &&
                      room.Objects.Count == 0 && room.Roots.Count == 0 && flag.Transform.Parent == null &&
                      flag.Transform.LocalMatrix.Equals(tip), "Unloading missed an owned branch");
            else
                Check(world.Count == 6 && bag.IsAlive && remote.IsAlive && bag.Transform.Parent == player.Transform &&
                      flag.Transform.Parent == bag.Transform && remote.Transform.Parent == spare.Transform &&
                      room.Objects.Count == 2 && room.Objects.Contains(bag) && room.Objects.Contains(remote),
                      "Destroy crossed a foreign owner");
        }

        int disabled = 0, cancelled = 0;
        // The remote parcel is still active when the hidden room is unloaded.
        var witness = (unload ? remote : cart).GetRequiredComponent<Observer>();
        witness.DuringDisable = () =>
        {
            CheckCut();
            Reject(() => scenes.UnloadScene(other));
            disabled++;
        };
        using var cancellation = room.CancellationToken.Register(() =>
        {
            CheckCut();
            Reject(() => scenes.UnloadScene(other));
            cancelled++;
        });
        try
        {
            for (int i = 0; i < 2; i++)
            {
                if (unload) scenes.UnloadScene(room);
                else cart.Destroy();
                CheckCut();
            }
        }
        // A missed retirement must not turn world disposal into a second test.
        finally { witness.DuringDisable = null; }
        Check(disabled == 1 && cancelled == (unload ? 1 : 0) &&
              room.CancellationToken.IsCancellationRequested == unload && scenes.CleanupFailures.Count == 0,
              "Observers saw a partial cut or a repeated cancellation");
        Reject(() => seat.Transform.LocalPosition = Vector2.Zero);
        Reject(() => player.Transform.SetParent(cart.Transform));
        if (unload) Reject(() => room.Instantiate(parcel));
        Check(events.All(script => script.Destroys == 0), "Premature OnDestroy");
        world.EndFrame();
        world.EndFrame();
        CheckCut();
        foreach (var script in events)
        {
            bool removed = unload || script.GameObject == cart || script.GameObject == seat;
            Check(script.IsAlive != removed && script.Disables == (removed ? 1 : 0) &&
                  script.Destroys == script.Disables, "Wrong cleanup across paused frame boundaries");
        }

        // Reattach to the still-running room. The old input receiver must apply
        // exactly one command to the preserved pose on the first resumed step.
        player.Transform.SetParent(spare.Transform);
        Check(player.Transform.WorldMatrix.Equals(pose) && player.Scene == null, "Remount changed the player");
        driver.Input = new(12, -4);
        world.Advance(0.25f);
        var moved = new Affine2D(pose.M00, pose.M01, pose.X + 3, pose.M10, pose.M11, pose.Y - 1);
        Check(player.Transform.WorldMatrix.Equals(moved) && driver.Updates == 2 && driver.Moves == 1 &&
              driver.Input == Vector2.Zero && driver.Awakes == 1 && driver.Starts == 1 &&
              driver.Disables == (unload ? 1 : 0) && driver.Enables == driver.Disables + 1 && driver.Destroys == 0,
              "First resumed input lost, delayed, duplicated or routed to a replacement");
        var expectedFlag = unload ? tip : new Affine2D(tip.M00, tip.M01, tip.X + 3, tip.M10, tip.M11, tip.Y - 1);
        Check(flag.Transform.WorldMatrix.Equals(expectedFlag), "Stale parent chain after remount");
        world.EndFrame();
        return driver.Moves;
    }

    public static void Run()
    {
        int afterDestroy = Ride(unload: false);
        int afterUnload = Ride(unload: true);
        Console.WriteLine($"Ownership destroy={afterDestroy} unload={afterUnload} inputs={afterDestroy + afterUnload}");
    }
}
