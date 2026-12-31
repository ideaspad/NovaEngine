using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.CompilerServices;
using System.Text.Json;
using System.Text.Json.Nodes;
using Nova.Assets;
using Nova.Ui;

static class Program
{
    private const string Panel = "c300000000000024";
    private const string Sprite = "d100000000000001";
    private const ulong ActionId = 9007199254740993;
    private static readonly List<string> Rejections = new();
    private static readonly List<ulong> Activations = new();
    private static int checks;

    private static void Require(bool ok, string reason)
    {
        if (!ok) throw new InvalidOperationException(reason);
        ++checks;
    }

    private static void Reject(string code, Action prepare)
    {
        try { prepare(); }
        catch (AssetFault failure) when (failure.Code == code)
        {
            Rejections.Add(code);
            return;
        }
        catch (UiException failure) when (failure.Status.ToString() == code)
        {
            Rejections.Add(code);
            return;
        }
        throw new InvalidOperationException($"Expected {code}");
    }

    private static AssetGraph Read(string folder)
    {
        var reader = new PreviewLoader(folder);
        var snapshot = reader.Prepare();
        reader.Verify(snapshot);
        return snapshot.Graph;
    }

    private static UiFrame Frame(ulong version) =>
        new(41, version, version, 1, 960, 540,
            Theme: new UiStyle(0x112233ff, "Segoe UI", 16, 400, Gap: 3, MotionMs: 140));

    private static FloatSlot Opacity(string side) => new(Panel, [side, "4"], "9", "11", "opacity", Sprite, "2");

    private static object Metrics(UiRow row) => new
    {
        row.TextWidth, row.TextHeight, row.Lines, row.Fallbacks, row.FontSize, row.Color,
        row.Bounds, row.Transform, row.Clip, row.ThemeMask, row.LocalMask, row.InstanceMask
    };

    private const string Other = "c300000000000027";

    // Keep the original files intact. Both roots declare 16 and 17. The width
    // is just above a binary32 midpoint, so rounding through double loses a bit.
    private static AssetGraph TwoRoots(string folder)
    {
        var loader = new PreviewLoader(folder);
        var snapshot = loader.Prepare();
        loader.Verify(snapshot);
        var files = snapshot.Hashes.Keys.ToDictionary(path => path, snapshot.Read);
        var ledger = JsonNode.Parse(files["assets.ids.json"].Span)!;
        ledger["events"]!.AsArray().Add(JsonSerializer.SerializeToNode(
            new { allocate = Other, locals = new[] { "18", "16", "17" } }));
        files["assets.ids.json"] = JsonSerializer.SerializeToUtf8Bytes(ledger);
        files["assets/other.json"] = """
            {"guid":"c300000000000027","type":"UI","schemaVersion":1,"children":[
              {"localId":"18","type":"Panel","layout":{"x":20,"y":30},"children":[
                {"localId":"16","type":"Text","text":"标题","layout":{"width":70,"height":40}},
                {"localId":"17","type":"Button","text":"重试","action":"retry",
                 "layout":{"width":80.0000038146972656250000000000000001,"height":35}}]}]}
            """u8.ToArray();
        return PreviewLoader.Decode(files);
    }

    private static void Reuse(string folder, AssetGraph original, AssetGraph empty)
    {
        using var ui = new UiSession();
        var graph = TwoRoots(Path.Combine(folder, "wide"));
        var calls = new List<ulong>();
        UiAction[] actions = [UiAction.Invoke("claim", ActionId, calls.Add)];
        var first = ui.Prepare(original, Panel, Frame(1), [], actions);
        var wide = ui.Prepare(graph, Panel, Frame(2) with { Frame = 1 }, [], actions);
        Require(first.Rows[1].Bounds.Width == 80 && wide.Rows[1].Bounds.Width == 120 &&
                ui.Present(first, 1, true) == UiStatus.Stale && ui.Present(wide, 1, true) == UiStatus.Ok,
                "same frame and root reused another graph");

        UiBinding[] bindings = [new(18, Local: new UiStyle(Gap: 7), Flow: UiFlow.Row),
                                new(17, Opacity("17"), Payload: 5)];
        actions[0] = UiAction.Invoke("retry", 51, calls.Add);
        var row = ui.Prepare(graph, Other, Frame(3), bindings, actions);
        Require(row.Rows.Count == 3 && row.Rows[2].RootGuid == 0xc300000000000027 &&
                row.Rows[2].Parent == 0 && row.Origins[2].Text == "重试" &&
                row.Origins[2].File == "assets/other.json" && row.Origins[2].Path == "/children/0/children/1" &&
                BitConverter.SingleToUInt32Bits(row.Rows[2].Bounds.Width) == 0x42a00001 &&
                row.Rows[2].Transform.M02 == 97 && row.Rows[2].Transform.M12 == 30 &&
                ui.Present(row, 2, true) == UiStatus.Ok, "root, exact width or row flow lost");

        // Replace entries in the very same lists while the first view is live.
        bindings[0] = bindings[0] with { Flow = UiFlow.Column };
        bindings[1] = bindings[1] with { Opacity = Opacity("16"), Payload = 6, Generation = 3 };
        actions[0] = UiAction.Invoke("retry", 52, id => calls.Add(id + 100));
        var pending = ui.Prepare(graph, Other, Frame(4), bindings, actions);
        try
        {
            ui.Prepare(graph, Other, Frame(5), bindings, []);
            throw new InvalidOperationException("cached action survived removal");
        }
        catch (AssetFault fault)
        {
            Require(fault.Code == "missing_action" && fault.File == "assets/other.json" &&
                    fault.Path == "/children/0/children/1/action", "wrong error on reused layout");
        }
        Require(ui.Present(pending, 3, true) == UiStatus.Stale && ui.InvokeAt(100, 40),
                "failed bind published or displaced the previous route");
        var column = ui.Prepare(graph, Other, Frame(5) with { Instance = 42 }, bindings, actions);
        var button = column.Rows[2];
        Require(button.Transform.M02 == 20 && button.Transform.M12 == 77 && button.Instance == 42 &&
                button.Generation == 3 && button.Payload == 6 && button.Action == 52 && button.Opacity == 1 &&
                ui.Present(column, 3, true) == UiStatus.Ok && !ui.InvokeAt(100, 40) && ui.InvokeAt(30, 80) &&
                calls.SequenceEqual([17UL, 117UL]), "cached dynamic binding or callback");
        Require(row.Rows[2].Action == 51 && row.Rows[2].Payload == 5 && row.Rows[2].Opacity == 0.25f &&
                row.Origins[2].Opacity!.Placements.SequenceEqual(["17", "4"]), "changed historical projection");
        var blank = ui.Prepare(empty, Panel, Frame(6), [], []);
        var again = ui.Prepare(empty, Panel, Frame(7), [], []);
        Require(blank.Rows.Count == 0 && again.Origins.Count == 0 && ui.Present(again, 4, true) == UiStatus.Ok &&
                !ui.InvokeAt(30, 80), "repeated empty root retained a route");
    }

    // The helper frame must be gone before collection, even under a tiered JIT.
    [MethodImpl(MethodImplOptions.NoInlining)]
    private static WeakReference<AssetGraph> PublishTemporary(UiSession ui, string folder)
    {
        var graph = Read(folder);
        UiAction[] actions = [UiAction.Invoke("claim", 1, static _ => { })];
        ui.Prepare(graph, Panel, Frame(1), [], actions);
        var current = ui.Prepare(graph, Panel, Frame(2), [], actions);
        Require(ui.Present(current, 1, true) == UiStatus.Ok, "temporary graph presentation");
        return new(graph);
    }

    public static void Main(string[] args)
    {
        var original = Read(Path.Combine(args[0], "original"));
        var wide = Read(Path.Combine(args[0], "wide"));
        var nested = Read(Path.Combine(args[0], "nested"));
        var empty = Read(Path.Combine(args[0], "empty"));
        var left = new UiBinding(16, Opacity("16"));
        var right = new UiBinding(17, Opacity("17"), new UiStyle(0xbbccddee, Padding: 2, MotionMs: 44),
                                  new UiStyle(Color: 0x772244ff, MotionMs: 0));
        UiBinding[] bindings = [left, right];
        UiAction[] actions = [UiAction.Invoke("claim", ActionId, Activations.Add)];
        int alternate = 0;
        UiAction[] changed = [UiAction.Invoke("claim", ActionId, _ => ++alternate)];
        using var session = new UiSession();
        var first = session.Prepare(original, Panel, Frame(1), bindings, actions);
        Require(session.Shown == null && !session.InvokeAt(680, 270), "candidate was interactive");
        Require(first.Rows.Count == 2 && first.Frame == 1 && first.Version == 1 &&
                first.Origins[1].Text == "右卡" && first.Language == "zh-CN", "lost UI source");
        var initial = first.Rows[1];
        Require(initial.LocalId == 17 && initial.Instance == 41 && initial.RootGuid == 0xc300000000000024 &&
                initial.Parent == uint.MaxValue && initial.Action == ActionId, "truncated identity");
        Require(initial.Transform.M02 == 660 && initial.Transform.M12 == 238 &&
                initial.Bounds.Width == 80 && initial.Bounds.Height == 64, "initial geometry");
        Require(initial.TextWidth > 0 && initial.TextHeight > 0 && initial.Lines > 0, "Chinese was not measured");
        Require(initial.ThemeMask == (StyleMask.FontSize | StyleMask.Family | StyleMask.Weight | StyleMask.Gap)
                && initial.LocalMask == StyleMask.Padding && initial.InstanceMask == (StyleMask.Color | StyleMask.Motion)
                && initial.Color == 0x772244ff && initial.Padding == 2 && initial.MotionMs == 0, "wrong style layer");
        Require(session.Present(first, 1, true) == UiStatus.Ok && session.Focus(1) == UiStatus.Ok, "initial focus");
        Require(!session.InvokeAt(760, 270) && session.HitTest(739, 270).Row == 1, "initial extent");
        var retry = session.Prepare(wide, Panel, Frame(2), bindings, changed);
        Require(retry.Rows[0].Opacity == 1 && retry.Rows[1].Opacity == 0.25f &&
                retry.Origins[1].Opacity!.Placements.SequenceEqual(["17", "4"]) &&
                retry.Origins[1].Opacity!.Layer == "placement", "wrong typed projection");
        Require(session.Present(retry, 2, false) == UiStatus.NotPresented &&
                session.Present(retry, 3, true) == UiStatus.Stale, "failed presentation replaced the view");
        Require(!session.InvokeAt(760, 270) && session.InvokeAt(680, 270) &&
                Activations.SequenceEqual([17UL]) && alternate == 0 && session.Focused == 1,
                "failed presentation rerouted action or focus");

        var abandoned = session.Prepare(wide, Panel, Frame(3), bindings, changed);
        Reject("invalid_action_signature", () => session.Prepare(wide, Panel, Frame(4), bindings,
              [new UiAction("claim", ActionId, (Action<string>)(_ => ++alternate))]));
        Require(session.Present(abandoned, 3, true) == UiStatus.Stale, "discarded candidate published");
        Reject("missing_action", () => session.Prepare(wide, Panel, Frame(4), bindings, []));
        Reject("invalid_action", () => session.Prepare(wide, Panel, Frame(4), bindings, [actions[0], actions[0]]));
        Reject("unknown_binding", () => session.Prepare(wide, Panel, Frame(4), [new UiBinding(250)], actions));
        Reject("duplicate_binding", () => session.Prepare(wide, Panel, Frame(4), [left, left], actions));
        var wrongField = right with { Opacity = Opacity("17") with { StableId = "1" } };
        Reject("invalid_projection", () => session.Prepare(wide, Panel, Frame(4), [wrongField], actions));
        var texture = new FloatSlot(Panel, ["17", "4"], "9", "12", "texture", "a001002003004005", "1");
        Reject("invalid_projection", () => session.Prepare(wide, Panel, Frame(4), [right with { Opacity = texture }], actions));
        Reject("MissingResource", () => session.Prepare(wide, Panel, Frame(4) with
            { Theme = new UiStyle(Family: "Nova Missing Font 01") }, bindings, actions));
        Require(session.Focused == 1 && session.Shown!.Version == 1, "rejected input displaced the old view");
        var fixedView = session.Prepare(wide, Panel, Frame(4), bindings, actions);
        using var second = new UiSession();
        var foreign = second.Prepare(empty, Panel, Frame(4), [], []);
        Require(foreign.Rows.Count == 0 && session.Present(foreign, 3, true) == UiStatus.Stale &&
                second.Present(fixedView, 3, true) == UiStatus.Stale, "accepted a foreign presentation");
        Require(second.Present(foreign, 3, true) == UiStatus.Ok && second.Shown!.Rows.Count == 0 &&
                !second.InvokeAt(680, 270), "empty UI produced an action");
        Require(session.Present(fixedView, 3, true) == UiStatus.Ok && session.Focused == 1 &&
                session.InvokeAt(760, 270) && !session.InvokeAt(780, 270), "repaired width or focus");
        Require(first.Rows[1].Bounds.Width == 80 && session.Shown!.Rows[1].Bounds.Width == 120,
                "mutated historical snapshot");

        var scaledFrame = Frame(5) with
        {
            Width = 1500, Height = 900, Scale = 1.5f, Safe = new UiInsets(12, 24, 16, 8),
            Theme = new UiStyle(Family: "Segoe UI", FontSize: 22)
        };
        var scaled = session.Prepare(wide, Panel, scaledFrame, bindings, changed);
        var row = scaled.Rows[1];
        Require(row.Transform.M00 == 1.5f && row.Transform.M02 == 1002 && row.Transform.M12 == 381 &&
                row.Clip == new UiRect(12, 24, 1472, 868) && row.TextHeight > initial.TextHeight,
                "scale, theme or safe area ignored");
        Require(!session.InvokeAt(1152, 429) && session.Present(scaled, 4, true) == UiStatus.Ok &&
                session.InvokeAt(1152, 429) && !session.InvokeAt(1182, 429) && alternate == 1 &&
                session.Focused == 1, "shown target transform or callback mismatch");
        var tree = session.Prepare(nested, Panel, Frame(6), bindings, actions);
        Require(tree.Rows.Count == 3 && tree.Rows[0].Parent == uint.MaxValue && tree.Rows[1].Parent == 0 &&
                tree.Rows[2].Parent == 0 && tree.Rows[2].LocalId == 17 &&
                tree.Origins[2].Path == "/children/0/children/1", "lost child order");
        Require(session.Present(tree, 5, true) == UiStatus.Ok && session.Focused == 2, "focus tracked row not identity");
        var disabled = session.Prepare(wide, Panel, Frame(7), [left, right with { Enabled = false }], actions);
        Require(session.Present(disabled, 6, true) == UiStatus.Ok && session.Focused == uint.MaxValue &&
                session.HitTest(760, 270).Input == UiInput.Block && !session.InvokeAt(760, 270),
                "disabled action or focus survived");
        var pending = session.Prepare(wide, Panel, Frame(8), bindings, changed);
        session.Invalidate();
        Require(session.Present(pending, 7, true) == UiStatus.Stale && !session.InvokeAt(200, 270),
                "invalidated input still active");
        Reject("Stale", () => session.Prepare(wide, Panel, Frame(9), bindings, actions));
        var fresh = session.Prepare(wide, Panel, Frame(9) with { BindingGeneration = 2 }, bindings, actions);
        Require(session.Present(fresh, 7, true) == UiStatus.Ok && session.InvokeAt(200, 270) &&
                Activations.SequenceEqual([17UL, 17UL, 16UL]) && alternate == 1, "wrong game action count");
        Reuse(args[0], original, empty);
        using var lifetime = new UiSession();
        var temporary = PublishTemporary(lifetime, Path.Combine(args[0], "original"));
        GC.Collect(GC.MaxGeneration, GCCollectionMode.Forced, blocking: true);
        Require(!temporary.TryGetTarget(out _) && lifetime.Shown!.Origins[1].Text == "右卡" &&
                lifetime.InvokeAt(680, 270), "session retained the graph or lost the shown view");
        Console.WriteLine(JsonSerializer.Serialize(new
        {
            checks, rejections = Rejections, activations = Activations, alternate,
            initial = Metrics(initial), scaled = Metrics(row),
            source = retry.Origins[1].Opacity!.Path, runtime = Environment.Version.ToString()
        }));
    }
}
