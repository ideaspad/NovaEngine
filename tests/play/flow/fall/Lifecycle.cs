using System.Text.Json;
using System.Text.Json.Nodes;
using Nova.Application;
using Nova.Gameplay;

namespace Check;

internal static class Lifecycle
{
    private sealed class BrokenFlight : Behaviour
    {
        internal static int Activations;
        protected override void Awake()
        {
            Activations++;
            throw new InvalidOperationException("Intentional activation failure");
        }
    }

    internal static object Handoff(StartInfo info, TextWriter trace)
    {
        var source = new TaskCompletionSource<SceneDefinition>();
        int starts = 0;
        using var game = new Driver(info, "activation", trace, _ => { ++starts; return source.Task; });
        game.Step();
        Task.Run(() =>
        {
            try { game.App.CancelInput(); throw new InvalidDataException("off-thread cancel"); }
            catch (InvalidOperationException) { }
            try { game.App.Dispose(); throw new InvalidDataException("off-thread disposal"); }
            catch (InvalidOperationException) { }
        }).GetAwaiter().GetResult();
        game.Step(0, 2, 480, 490);
        game.Cancel();
        game.Step(0, 3, 480, 490);
        game.Check(starts == 0 && game.Cell(3101, 8) == 8, "interrupted launch");
        game.Tap(480, 490);
        game.Tap(480, 490);
        game.Check(starts == 1 && game.Cell(3101, 8) == 8, "pending overlay");
#if !NOVA_PACK_ONLY
        var original = game.App.Inspect();
        game.Check(game.State.GetProperty("request").GetProperty("status").GetString() == "pending",
                   "premature handoff");
#endif
        source.SetResult(new("broken", builder => builder.Create("Flight").AddComponent<BrokenFlight>(), () => { }));
        game.Check(BrokenFlight.Activations == 0, "activated outside the safe point");
        game.Step();
        game.Check(game.Cell(3200, 8) == 1 && BrokenFlight.Activations == 1, "missing recovery view");
#if !NOVA_PACK_ONLY
        var failure = game.App.Inspect();
        var request = game.State.GetProperty("request");
        game.Check(request.GetProperty("status").GetString() == "activation_failed" &&
                   request.GetProperty("failures")[0].GetProperty("stage").GetString() == "Awake" &&
                   request.GetProperty("committed").GetUInt64() == failure.Load && failure.Load != original.Load,
                   "post-commit failure reported as rejection");
#endif
        game.Tap(480, 490);
        game.Check(game.Cell(3101, 8) == 8 && BrokenFlight.Activations == 1, "explicit return");
#if !NOVA_PACK_ONLY
        game.Check(game.App.Inspect().Load != original.Load, "old hangar resurrected");
#endif
        var late = new TaskCompletionSource<SceneDefinition>();
        bool cancelled = false;
        using (var other = new Driver(info, "late", trace, token =>
        {
            token.Register(() => cancelled = true);
            return late.Task;
        }))
        {
            other.Step();
            other.Tap(480, 490);
        }
        late.SetResult(source.Task.Result);
        game.Step();
        game.Check(cancelled && BrokenFlight.Activations == 1, "late activation after exit");
        return new { starts, activations = BrokenFlight.Activations, cancelled, frames = game.Number, commands = game.Digest() };
    }

#if !NOVA_PACK_ONLY
    internal static object Reload(StartInfo info, TextWriter trace)
    {
        string scene = Path.Combine(info.Content, "Assets", "hangar.json");
        string template = Path.Combine(info.Content, "Assets", "ship.json");
        var original = File.ReadAllBytes(scene);
        var ship = File.ReadAllBytes(template);
        using var game = new Driver(info, "reload", trace);
        game.Step();
        game.Step(500);
        var old = game.App.Inspect();
        var pixels = game.Words.ToArray();

        File.Delete(template); // This process only receives the probe's isolated source copy.
        game.Tap(480, 490);
        var request = game.State.GetProperty("request");
        game.Check(request.GetProperty("status").GetString() == "rejected" &&
                   request.GetProperty("committed").ValueKind == JsonValueKind.Null &&
                   game.App.Inspect().Load == old.Load && game.Words.SequenceEqual(pixels), "missing template");
        File.WriteAllBytes(template, ship);

        var root = JsonNode.Parse(original)!;
        var rows = root["children"]!.AsArray();
        var third = rows[2]!;
        rows.RemoveAt(2);
        rows.Insert(0, third);
        var speed = JsonNode.Parse("""{"placements":[],"node":"9","component":"11","field":"speed","value":-1}""")!;
        third["overrides"] = new JsonArray(speed);
        File.WriteAllText(scene, root.ToJsonString());
        int swaps = 0;
        try { game.App.Reload(() => ++swaps); throw new InvalidDataException("accepted negative speed"); }
        catch (Nova.Assets.AssetFault error) when (error.Code == "field_out_of_range") { }
        game.Step();
        game.Check(swaps == 0 && game.Words.SequenceEqual(pixels), "invalid value replaced the view");

        speed["value"] = 80;
        File.WriteAllText(scene, root.ToJsonString());
        try
        {
            game.App.Reload(() => throw new IOException("intentional image failure"));
            throw new InvalidDataException("image callback was skipped");
        }
        catch (IOException error) when (error.Message == "intentional image failure") { }
        game.Step();
        game.Check(game.App.Inspect().World == old.World && game.Words.SequenceEqual(pixels), "partially applied F5");
        game.Step(0, 2, 480, 490);
        game.App.Reload(() => ++swaps);
        try { game.App.Inspect(); throw new InvalidDataException("inspected a not-yet-presented reload"); }
        catch (InvalidOperationException) { }
        game.Step();
        game.Step(0, 3, 480, 490);
        game.Step(500);
        var next = game.App.Inspect();
        game.Check(next.World != old.World && swaps == 1 && game.Cell(3101, 8) == 8, "stale press");
        var target = next.Targets.Single(target => target.Id == "ship-18");
        var address = JsonSerializer.SerializeToElement(target.Source, Driver.Json);
        var binding = address.GetProperty("address");
        game.Check(binding.GetProperty("placements")[0].GetString() == "18" &&
                   binding.GetProperty("stableId").GetString() == "1" && address.GetProperty("runtime").GetInt32() == 80 &&
                   target.X == 312 && target.Y == 78, "wrong placement after F5");
        foreach (uint id in new uint[] { 16, 17, 18 })
            game.Check(BitConverter.UInt32BitsToSingle(game.Cell(2000 + id, 2)) == (id == 18 ? 408 : 388),
                       "override affected another ship");

        game.Tap(480, 490);
        game.Tap(624, 446);
        game.Step(1_000);
        game.Check(game.State.GetProperty("ticks").GetInt32() == 15, "missed 150ms cap");
        File.WriteAllBytes(scene, original);
        game.App.Reload(() => ++swaps);
        game.Step(50);
        game.Check(game.State.GetProperty("ticks").GetInt32() == 20 &&
                   game.State.GetProperty("x").GetSingle() == 624 && swaps == 2, "preview speed affected battle");
        return new { missing = request.GetProperty("error"), swaps, original = old.World, edited = next.World, address,
                     peak = DenseDigits(info, scene) };
    }

    private static int DenseDigits(StartInfo info, string scene)
    {
        string ids = Path.Combine(info.Content, "assets.ids.json");
        byte[] original = File.ReadAllBytes(scene);
        byte[] ledger = File.ReadAllBytes(ids);
        var data = JsonNode.Parse(original)!;
        var events = JsonNode.Parse(ledger)!["events"]!.AsArray();
        string[] numbers = ["88", "188", "18446744073709551588"];
        for (int i = 0; i < numbers.Length; i++)
        {
            var child = data["children"]![i]!;
            events.Add(new JsonObject { ["retireLocal"] = "c211000000000001", ["localId"] = child["localId"]!.GetValue<string>() });
            child["localId"] = numbers[i];
            events.Add(new JsonObject { ["addLocal"] = "c211000000000001", ["localId"] = numbers[i] });
        }
        try
        {
            File.WriteAllText(scene, data.ToJsonString());
            File.WriteAllText(ids, events.Root.ToJsonString());
            using var game = new Driver(info, "digits");
            game.Step();
            game.Check(game.Count <= GameFrame.MaxSprites && game.Cell(3101, 8) == 8 &&
                       game.App.Inspect().Targets.Any(t => t.Id == "ship-" + numbers[2]), "dense labels or ID truncation");
            game.Tap(480, 490);
            game.Check(game.Cell(2000, 9) != 0, "cannot launch after large IDs");
            return game.Peak;
        }
        finally
        {
            File.WriteAllBytes(scene, original);
            File.WriteAllBytes(ids, ledger);
        }
    }
#endif
}
