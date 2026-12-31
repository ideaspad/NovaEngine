#nullable enable

using System;
using System.Linq;
using Nova.Assets;
using Nova.Gameplay;

namespace RoomGame;

internal static class Program
{
    private const string MainGuid = "c400000000000001", ExtraGuid = "c400000000000002";
    private const string PairGuid = "c400000000000003", RoomGuid = "c400000000000004", GateGuid = "c400000000000005";
    private const string First = "9007199254740992/4", Second = "9007199254740993/4";

    private sealed record Room(Door Door, Switch Button);

    private static void Check(bool condition, string reason)
    {
        if (!condition) throw new InvalidOperationException(reason);
    }

    // Locate the two devices independently of the game's channel lookup and serialized order.
    private static Room Locate(Scene scene, string placements, float speed, GameObject? root = null)
    {
        GameObject Find(string id)
        {
            var address = new ObjectSource(root == null ? scene.Guid : RoomGuid, placements, GateGuid, id);
            return scene.Objects.Single(obj => obj.Source == address &&
                                               (root == null || obj.Transform.Parent == root.Transform));
        }

        Door door = Find("9").GetRequiredComponent<Door>();
        Switch button = Find("10").GetRequiredComponent<Switch>();
        Check(door.GameObject.Scene == scene && button.GameObject.Scene == scene && scene.IsLoaded &&
              door.IsAlive && button.IsAlive && door.Awakes == 1 && button.Awakes == 1,
              $"Incomplete room at {placements}");
        Check(button.Target == door && button.TargetChannel == 7 && door.Channel == 7 && door.Speed == speed,
              $"Wrong room link or speed at {placements}");
        Check(!door.IsOpen && door.Toggles == 0 && door.Progress == 0, "New door inherited another instance's state");
        return new Room(door, button);
    }

    private static void Press(Room selected, Room[] rooms)
    {
        var before = rooms.Select(room => (room.Door.Toggles, room.Door.IsOpen)).ToArray();
        selected.Button.Press();
        for (int i = 0; i < rooms.Length; ++i)
        {
            bool changed = ReferenceEquals(rooms[i], selected);
            Door door = rooms[i].Door;
            Check(door.Toggles == before[i].Toggles + (changed ? 1 : 0) &&
                  door.IsOpen == (before[i].IsOpen ^ changed), "Switch changed the wrong door");
        }
    }

    private static void Retired(Room room)
    {
        Check(!room.Door.IsAlive && !room.Button.IsAlive &&
              room.Door.GameObject.World.Find(room.Door.GameObject.Id) == null, "Replaced room still visible");
        try { room.Button.Press(); }
        catch (InvalidOperationException) { return; }
        throw new InvalidOperationException("Switch from a retired scene is still usable");
    }

    private static void Run(AssetGraph graph, Action verify)
    {
        using var game = new World();
        using var preview = new World();
        SceneDefinition Define(string guid) =>
            SceneAssets.Scene(graph, guid, Bindings.Configure, Bindings.Bind, verify);
        SceneDefinition start = Define(MainGuid);
        GameObject resident = game.Create("resident");
        Scene main = game.Scenes.LoadScene(start);
        Scene extra = game.Scenes.LoadScene(Define(ExtraGuid), LoadSceneMode.Additive);
        Scene sample = preview.Scenes.LoadScene(start);
        Check(game.Scenes.Main == main && main != sample && game.Scenes.Loaded.Count == 2 &&
              main.InstanceId != extra.InstanceId && preview.Scenes.Main == sample,
              "Loading an additive scene or preview replaced the main scene");
        Room primary = Locate(main, First, 1);
        Room additional = Locate(extra, Second, 2);
        Room independent = Locate(sample, First, 1);

        // These two copies even share their scene and complete source address.
        Prefab template = SceneAssets.Prefab(graph, RoomGuid, Bindings.Configure, Bindings.Bind, verify);
        GameObject a = extra.Instantiate(template), b = extra.Instantiate(template);
        Check(a != b && a.Source == b.Source && a.Scene == extra && b.Scene == extra, "Prefab identity lost");
        Room copyA = Locate(extra, "4", 1, a);
        Room copyB = Locate(extra, "4", 1, b);
        Room[] initial = [primary, additional, independent, copyA, copyB];
        foreach (Room room in initial) Press(room, initial);
        game.Advance(0.25f);
        game.EndFrame();
        Check(primary.Door.Progress == 0.25f && additional.Door.Progress == 0.5f &&
              independent.Door.Progress == 0 && copyA.Door.Progress == 0.25f && copyB.Door.Progress == 0.25f,
              "Wrong door speed or preview advanced with game");

        Scene replacement = game.Scenes.LoadScene(Define(PairGuid));
        Check(game.Scenes.Main == replacement && game.Scenes.Loaded.Count == 2 &&
              game.Scenes.Loaded.Contains(extra) && extra.IsLoaded && !main.IsLoaded &&
              replacement.InstanceId != main.InstanceId && replacement.InstanceId != extra.InstanceId &&
              resident.IsAlive && resident.Scene == null && game.Find(resident.Id) == resident,
              "Default load affected objects outside the main scene");
        Check(preview.Scenes.Main == sample && preview.Scenes.Loaded.Count == 1 &&
              independent.Door.IsAlive && independent.Door.Progress == 0 &&
              additional.Door.IsOpen && additional.Door.Toggles == 1 && additional.Door.Progress == 0.5f,
              "Replacement reset the preview or additive instance");
        Retired(primary);
        Room left = Locate(replacement, First, 1);
        Room right = Locate(replacement, Second, 2);
        Room[] live = [left, right, additional, independent, copyA, copyB];
        Press(right, live);
        game.Advance(0.125f);
        game.EndFrame();
        Retired(primary);
        Check(right.Door.Progress == 0.25f && left.Door.Progress == 0, "Placement override leaked");
        Press(left, live);
        game.Advance(0.125f);
        game.EndFrame();
        Check(right.Door.Progress == 0.5f && left.Door.Progress == 0.125f, "Override did not affect gameplay");
        foreach (Room survivor in initial.Skip(1)) Press(survivor, live);
        verify();
        Console.WriteLine($"Rooms main={main.InstanceId} additive={extra.InstanceId} " +
                          $"replacement={replacement.InstanceId} preview={sample.InstanceId}");
    }

    public static int Main(string[] args)
    {
        try
        {
            if (args.Length != 1) throw new ArgumentException("Expected a project directory");
            var loader = new PreviewLoader(args[0]);
            PreviewSnapshot snapshot = loader.Prepare();
            Run(snapshot.Graph, () => loader.Verify(snapshot));
            Failures.Run(snapshot.Graph, PairGuid, RoomGuid);
            return 0;
        }
        catch (Exception error)
        {
            Console.Error.WriteLine(error);
            return 1;
        }
    }
}
