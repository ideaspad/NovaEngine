#nullable enable
using System;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using System.Text.Json;
using System.Threading.Tasks;
using Nova.Authoring;
using Nova.Composition;
using Nova.Effects;
using Nova.Gameplay;
using Nova.Generated;
using Nova.Ui;

// An out-of-tree application. Only public, installed assemblies are referenced.
internal static class Probe
{
    private static void Check(bool success, string reason)
    {
        if (!success) throw new InvalidOperationException(reason);
    }

    public static void Main(string[] args)
    {
        string profile = args[0], directory = args[1], key = args[2], assetsPin = args[3];
        foreach (var library in new[] { typeof(UiListIndex), typeof(EffectPlan), typeof(Composer) })
        {
            var metadata = library.Assembly.GetCustomAttributes<AssemblyMetadataAttribute>()
                .ToDictionary(item => item.Key, item => item.Value);
            Check(metadata["Nova.Profile"] == profile && metadata["Nova.Catalog"] == ProjectFactory.Digest
                && metadata["Nova.Assets"] == assetsPin, $"mixed library {library.Name}");
        }

        var prepared = profile == "pack" ? ProjectScene.Prepare(directory, key, args[4], args[5])
                                          : ProjectScene.Prepare(directory, key);
        using var world = new World();
        var original = prepared.Load(world);
        var request = world.Scenes.RequestLoadScene(_ => Task.FromResult(prepared.Definition),
                                                    LoadSceneMode.Additive);
        Check(!request.Completion.IsCompleted, "published before EndFrame");
        world.EndFrame();
        Check(request.Completion.IsCompletedSuccessfully, "additive request failed");
        var second = prepared.Resolve(request.Completion.Result);
        var objects = new List<GameObject>();
        original.Scene.GetObjects(objects);
        int size = objects.Count;
        Check(size > 0 && original.Bindings.Count > 0 && original.Bindings.Count == second.Bindings.Count
            && objects.SequenceEqual(original.Scene.Objects) && objects.All(x => x.Scene == original.Scene),
            "wrong scene membership");
        second.Scene.GetObjects(objects);
        Check(objects.Count == size && objects.All(x => x.Scene == second.Scene)
            && original.Scene.InstanceId != second.Scene.InstanceId, "additive ownership mismatch");
        world.Scenes.UnloadScene(second.Scene);
        world.EndFrame();
        Check(!second.Scene.IsLoaded && objects.All(x => !x.IsAlive) && world.Scenes.Main == original.Scene
            && original.Bindings.All(row => row.Object.IsAlive), "wrong unload lifetime");

        // Exercise the managed parts without requiring a window or loading native services.
        var list = new UiListIndex([1, 2, 3, 4, 5], 4, 3);
        var window = list.Locate(5, 0);
        var plan = new EffectPlan([new EffectEmitter(1, 2, 3, 1, 200, 1, 42)], []);
        var layout = new UiSnapshot(1, 1, 1, 1, 1, 1, [], [], "en", null);
        var frame = Composer.Build(layout, 640, 480, [], []);
        Check(window.Top == 2 && window.Count == 4 && plan.Emitters.Single().Seed == 42
            && frame.Commands.IsEmpty, "managed presentation mismatch");
        Console.WriteLine(JsonSerializer.Serialize(new
        {
            ok = true, profile, key, catalog = ProjectFactory.Digest, objects = size, fields = original.Bindings.Count,
            main = original.Scene.InstanceId, unloaded = second.Scene.InstanceId, request = request.Id,
            listTop = window.Top, emitters = plan.Emitters.Count
        }));
    }
}
