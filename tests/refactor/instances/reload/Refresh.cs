#nullable enable

using System;
using System.IO;
using System.Linq;
using Nova.Assets;
using Nova.Gameplay;

namespace RoomGame;

internal static class Refresh
{
    internal const string Pair = "c400000000000003", Room = "c400000000000004", Gate = "c400000000000005";
    internal const string First = "9007199254740992/4", Second = "9007199254740993/4";

    internal static void Check(bool ok, string step)
    {
        if (!ok) throw new InvalidOperationException(step);
    }

    internal sealed class Device(Scene scene, string address)
    {
        private static GameObject Find(Scene owner, string path, string id) =>
            owner.Objects.Single(obj => obj.Source == new ObjectSource(Pair, path, Gate, id));

        public Door Door { get; } = Find(scene, address, "9").GetRequiredComponent<Door>();
        public Switch Button { get; } = Find(scene, address, "10").GetRequiredComponent<Switch>();

        public void Expect(float speed, int toggles = 0, float progress = 0)
        {
            Check(scene.IsLoaded && Door.IsAlive && Button.IsAlive && Button.Target == Door &&
                  Door.Awakes == 1 && Button.Awakes == 1 && Door.Speed == speed &&
                  Door.Toggles == toggles && Door.IsOpen == (toggles % 2 == 1) && Door.Progress == progress &&
                  Find(scene, address, "9").GetRequiredComponent<Door>() == Door &&
                  Find(scene, address, "10").GetRequiredComponent<Switch>() == Button,
                  $"Unexpected instance or state at {address}, expected speed={speed} toggles={toggles} progress={progress}");
        }
    }

    internal static void Step(World world)
    {
        world.Advance(0.125f);
        world.EndFrame();
    }

    public static void Run(string root, string variant)
    {
        string project = Path.Combine(root, "project");
        string gate = Path.Combine(project, "assets", "gate.json");
        byte[] original = File.ReadAllBytes(Path.Combine(root, "changes", "old.json"));
        byte[] replacement = File.ReadAllBytes(Path.Combine(root, "changes", "new.json"));
        var loader = new PreviewLoader(project);
        var before = loader.Prepare();
        Check(before.Read("assets/gate.json").Span.SequenceEqual(original), "Initial project does not match old.json");
        using var game = new World();
        using var view = new World();
        var preview = new ScenePreview(view, Pair, Bindings.Configure, Bindings.Bind);
        var initial = preview.Prepare(before.Graph, before.Digest, () => loader.Verify(before));
        var sample = preview.Rebuild(initial);
        var prior = preview.Definition ?? throw new InvalidOperationException("Expected a published definition");
        var live = game.Scenes.LoadScene(prior);
        float oldSpeed = variant == "shadow" ? 2.5f : 1;
        float newSpeed = variant == "shadow" ? 2.5f : 3;
        var left = new Device(live, First);
        var right = new Device(live, Second);
        var oldView = new Device(sample, Second);
        left.Button.Press();
        Step(game);
        oldView.Button.Press();
        Step(view);

        void CheckGame()
        {
            Check(game.Scenes.Main == live, "Refreshing a preview replaced the running game");
            left.Expect(oldSpeed, 1, oldSpeed / 8);
            right.Expect(2);
        }

        void CheckPreview()
        {
            Check(view.Scenes.Main == sample && preview.Instance == sample &&
                  preview.AppliedRevision == before.Digest, "Implicit preview rebuild");
            oldView.Expect(2, 1, 0.25f);
            CheckGame();
        }

        CheckPreview();
        Arguments.Run(before, variant, edited: false, () => loader.Verify(before));
        loader.Verify(before);
        string result;
        try
        {
            File.WriteAllBytes(gate, replacement);
            var after = loader.Prepare(before, Pair);
            Check(before.Digest != after.Digest && before.Read("assets/gate.json").Span.SequenceEqual(original) &&
                  after.Read("assets/gate.json").Span.SequenceEqual(replacement), "Expected two distinct source snapshots");
            var pending = preview.Prepare(after.Graph, after.Digest, () => loader.Verify(after));
            Check(preview.Definition == prior && preview.Revision == before.Digest, "Preparation published a definition");
            CheckPreview();
            preview.Publish(pending);
            var current = preview.Definition ?? throw new InvalidOperationException("Expected the new definition");
            Check(current != prior && preview.Revision == after.Digest, "Edited definition did not publish");
            CheckPreview();

            // Use the new definition in the live World while the old preview is still visible.
            var fresh = game.Scenes.LoadScene(current, LoadSceneMode.Additive);
            var additional = new Device(fresh, First);
            additional.Expect(newSpeed);
            new Device(fresh, Second).Expect(2);
            CheckPreview();
            var rebuilt = preview.Rebuild();
            view.EndFrame();
            Check(view.Scenes.Main == rebuilt && preview.Instance == rebuilt && preview.AppliedRevision == after.Digest &&
                  !sample.IsLoaded && !oldView.Door.IsAlive && !oldView.Button.IsAlive, "Explicit preview rebuild failed");
            var changed = new Device(rebuilt, First);
            var local = new Device(rebuilt, Second);
            changed.Expect(newSpeed);
            local.Expect(2);
            changed.Button.Press();
            local.Button.Press();
            Step(view);
            changed.Expect(newSpeed, 1, newSpeed / 8);
            local.Expect(2, 1, 0.25f);
            additional.Expect(newSpeed);
            var argument = Arguments.Run(after, variant, edited: true, () => loader.Verify(after));
            CheckGame();

            left.Button.Press();
            additional.Button.Press();
            Step(game);
            left.Expect(oldSpeed, 2);
            right.Expect(2);
            additional.Expect(newSpeed, 1, newSpeed / 8);
            changed.Expect(newSpeed, 1, newSpeed / 8);
            loader.Verify(after);
            result = FormattableString.Invariant(
                $"Refresh variant={variant} live={left.Door.Speed} preview={changed.Door.Speed} local={local.Door.Speed} argument={argument.Speed} source={argument.Layer}");
        }
        finally { File.WriteAllBytes(gate, original); }
        Check(loader.Prepare().Digest == before.Digest, "Reload changed the original project");
        Console.WriteLine(result);
    }
}
