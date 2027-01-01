using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;
using Nova.Assets;
using Nova.Declarations;
using Nova.Ui;

// Injected receipts only. The host's GPU submission and visible presentation are separate checks.
internal static class Program
{
    private const ulong Key = 9007199254740993;
    private static int checks;
    private static readonly List<object> Steps = new();

    private static void Check(bool success, string reason)
    {
        if (!success) throw new InvalidOperationException(reason);
        ++checks;
    }

    private static void Reject(UiStatus status, Action action)
    {
        try { action(); }
        catch (UiException error) when (error.Status == status) { ++checks; return; }
        throw new InvalidOperationException($"Expected {status}");
    }

    private static UiFrame Frame(ulong n, ulong binding = 1) => new(8, n, n, binding, 320, 200);
    private static FloatSlot Source(string placement) =>
        new("c222000000000001", [placement], "9", "11", "width", "f222000000000001", "1");

    private static UiControl Button(float width = 80, ulong id = 1, string placement = "16")
    {
        UiRect box = new(0, 0, width, 40);
        return new(new(7, 8, id, 9, Key, Source(placement)), box, [new(UiPaintSlot.Background, box)],
                   UiInput.Receive, id);
    }

    private static UiDisplay Show(UiViewport v, UiFrame frame, params UiControl[] controls)
    {
        var candidate = v.Prepare(frame, controls);
        Check(candidate.Submission == 0, "candidate already shown");
        Check(v.Present(candidate, frame.Version, true) == UiStatus.Ok, "could not present");
        Check(v.Shown!.Submission == frame.Version && candidate.Submission == 0, "mutable receipt");
        return v.Shown!;
    }

    private static void Click(UiViewport viewport, float x, float y, ulong expected)
    {
        var down = viewport.Press(1, x, y);
        var up = viewport.Release(1, x, y);
        Check(!down.Activated && down.Action == 0 && up.Action == expected &&
              up.Activated == (expected != 0), $"unexpected action at ({x}, {y})");
        Check(!viewport.Release(1, x, y).Activated, "replayed release");
        Steps.Add(new { frame = viewport.Shown!.Frame.Frame, viewport.Shown.Submission, x, y,
                        up.Action, up.Activated, owner = up.Owner?.LocalId, up.Consumed });
    }

    private static void Receipts()
    {
        UiViewport view = new(), other = new();
        var first = view.Prepare(Frame(1), [Button()]);
        var foreign = other.Prepare(Frame(1), [Button()]);
        Check(view.Shown == null && view.HitTest(10, 20).Status == UiStatus.Unavailable,
              "candidate was interactive");
        Check(view.Present(foreign, 1, true) == UiStatus.Stale, "accepted another target's receipt");
        Check(view.Present(first, 1, true) == UiStatus.Ok, "foreign receipt retired the candidate");
        var original = view.Shown!;
        Click(view, 100, 20, 0);
        var submitted = view.Prepare(Frame(2, 2), [Button(120)]);
        Check(view.Present(submitted, 0, false) == UiStatus.NotPresented, "failed submission published");
        Check(view.Present(submitted, 2, true) == UiStatus.Stale, "failed submission replayed");
        Click(view, 100, 20, 0);
        view.Press(5, 10, 20);
        var displayed = view.Prepare(Frame(3, 2), [Button(120)]);
        Check(view.Present(displayed, 3, false) == UiStatus.NotPresented && ReferenceEquals(original, view.Shown),
              "failed presentation replaced the old display");
        Check(view.Release(5, 10, 20).Activated, "discarded binding cancelled the old capture");
        Click(view, 100, 20, 0);
        var reused = view.Prepare(Frame(4), [Button(120)]);
        Check(view.Present(reused, 3, true) == UiStatus.Stale, "reused a failed display's submission");
        var old = view.Prepare(Frame(5), [Button(120)]);
        Reject(UiStatus.InvalidTree, () => view.Prepare(Frame(6), [Button(), Button()]));
        Check(view.Present(old, 5, true) == UiStatus.Stale, "invalid build left a publishable candidate");
        var wide = Show(view, Frame(6), Button(120));
        Click(view, 100, 20, 1);
        Click(view, 120, 20, 0);
        Check(original.Commands[0].Pixels.Width == 80 && wide.Commands[0].Pixels.Width == 120,
              "historical pixels changed");
        Reject(UiStatus.Stale, () => view.Prepare(Frame(6), [Button()]));
        var repaint = Frame(7) with { Frame = 6 };
        Show(view, repaint, Button(120));
        var revoked = view.Prepare(Frame(8), [Button(120)]);
        view.Invalidate();
        Check(view.Present(revoked, 8, true) == UiStatus.Stale && view.HitTest(100, 20).Status == UiStatus.Stale,
              "revoked bindings remained interactive");
        Reject(UiStatus.Stale, () => view.Prepare(Frame(9), [Button()]));
        Show(view, Frame(9, 2), Button(120));
        Reject(UiStatus.Stale, () => view.Prepare(Frame(10, 1), [Button()]));
        Click(view, 100, 20, 1);
    }

    private static void Skins()
    {
        UiViewport view = new();
        UiRect box = new(0, 0, 80, 40);
        string[] path = ["16"];
        UiPart[] parts = [new(UiPaintSlot.Foreground, box, 4), new(UiPaintSlot.Content, box, 2),
                          new(UiPaintSlot.Effect, box, 3), new(UiPaintSlot.Background, box, 1),
                          new(UiPaintSlot.Content, box, 5)];
        UiControl left = Button();
        left = left with { Owner = left.Owner with { Source = Source("16") with { Placements = path } },
                           Parts = parts };
        var right = Button(80, 2, "18") with { Transform = new(1, 0, 50, 0, 1, 0) };
        UiControl[] rows = [left, right];
        var candidate = view.Prepare(Frame(1), rows);
        path[0] = "99";
        rows[1] = left;
        parts[0] = default;
        Check(view.Present(candidate, 1, true) == UiStatus.Ok, "could not display skin");
        var shown = view.Shown!;
        Check(shown.Commands.Select(c => c.Part.Texture).SequenceEqual(new uint[] { 1, 2, 5, 3, 4, 0 }),
              "slot sort moved a title past the next control or reordered text runs");
        Check(shown.Commands[3].Input == UiInput.Pass && shown.Commands[3].Action == 0 &&
              shown.Commands[4].Action == 1 && shown.Commands[4].Owner.Source!.Placements[0] == "16" &&
              shown.Controls[0].Parts[0].Texture == 4, "skin provenance or copied storage changed");
        var stack = shown.HitStack(60, 20);
        Check(stack.Count == 2 && stack[0].Action == 2 && stack[1].Action == 1 &&
              stack.All(hit => hit.Known), "paint and input order diverged");
        Click(view, 30, 20, 1);
        Click(view, 60, 20, 2);
        // Repeated template-local IDs must be distinguishable by their full placement chains.
        var repeated = right with { Owner = right.Owner with { LocalId = left.Owner.LocalId } };
        Show(view, Frame(2), Button(), repeated);
        Click(view, 60, 20, 2);
        var effect = right with { Parts = [new(UiPaintSlot.Effect, box)] };
        Show(view, Frame(3), Button(), effect);
        Click(view, 60, 20, 1);
        var unknown = right with { Input = null, Owner = right.Owner with { Source = null } };
        Show(view, Frame(4), Button(), unknown);
        Check(!view.Shown!.Commands[1].Known && !view.Shown.HitStack(60, 20)[0].Known, "guessed a custom origin");
        Click(view, 60, 20, 1);
        var modal = right with { Parts = [], Input = UiInput.Block };
        Show(view, Frame(5), Button(), modal);
        Check(view.HitTest(60, 20).Input == UiInput.Block, "transparent modal passed through");
        Click(view, 60, 20, 0);
    }

    private static void Geometry()
    {
        UiViewport view = new();
        var control = Button() with { Transform = new(2, 0, 10, 0, 1.5f, 20), Clip = new(50, 10, 160, 90),
                                      InnerClip = new(0, 35, 130, 30), Opacity = 0.5f, Blend = UiBlend.Additive };
        var frame = Frame(1) with { Target = 6, TargetGeneration = 3, Safe = new(0, 0, 190, 0) };
        var display = Show(view, frame, control);
        var cmd = display.Commands.Single();
        Check(cmd.Pixels == new UiRect(50, 35, 80, 30) && cmd.UV == new UiRect(0.25f, 0.25f, 0.5f, 0.5f) &&
              cmd.Blend == UiBlend.Additive && cmd.Opacity == 0.5f && cmd.Target == 6 && cmd.TargetGeneration == 3,
              "clipping lost UV coordinates, target or blend");
        for (int y = 0; y < 100; ++y)
            for (int x = 0; x < 210; ++x)
            {
                bool inside = x >= 50 && x < 130 && y >= 35 && y < 65;
                Check((view.HitTest(x, y).Action == 1) == inside, "clip sample disagreed with geometry");
            }
        Click(view, 50, 35, 1);
        Click(view, 130, 35, 0);
        Click(view, 50, 65, 0);
        Show(view, frame with { Version = 2 }, control with { InnerClip = new(0, 20, 20, 30) });
        Check(view.Shown!.Commands.Count == 0 && view.Shown.HitStack(80, 40).Count == 0, "empty clip contributed");
        Reject(UiStatus.InvalidArgument, () => view.Prepare(frame with { Version = 3 },
            [control with { Transform = new(0, 1, 0, -1, 0, 0) }]));
        Reject(UiStatus.InvalidArgument, () => view.Prepare(frame with { Version = 3 },
            [control with { Opacity = float.NaN }]));
        foreach (var size in new[] { (1080, 1800), (1080, 2400), (720, 1600), (768, 1024), (393, 853) })
        {
            var portrait = new UiViewport();
            float scale = Math.Min(size.Item1 / 1080f, size.Item2 / 1800f);
            float x = size.Item1 * 0.75f, y = size.Item2 * 0.85f;
            var target = Frame(1) with { Width = size.Item1, Height = size.Item2, Scale = scale };
            for (int step = 0; step < 2; ++step)
            {
                float width = step == 0 ? 378 : 420;
                UiRect local = new(-width / 2, -76, width, 152);
                var button = Button() with { Bounds = local, Parts = [new(UiPaintSlot.Content, local, 13)],
                                             Transform = new(scale, 0, x, 0, scale, y) };
                UiCommand draw = Show(portrait, target with { Version = (ulong)(1 + step) }, button).Commands.Single();
                Check(draw.UV == new UiRect(0, 0, 1, 1) && draw.Pixels.Width == width * scale,
                      "unclipped geometry lost subpixel precision");
                Click(portrait, MathF.Round(x + 200 * scale), MathF.Round(y), (ulong)step);
                Click(portrait, draw.Pixels.X + draw.Pixels.Width, y, 0);
            }
        }
    }

    private static void Captures()
    {
        UiViewport v = new(), other = new();
        UiControl button = Button();
        Show(v, Frame(1), button);
        Show(other, Frame(1), button);
        var a = v.Press(3, 30, 10);
        var foreign = other.Press(3, 30, 10);
        v.Blur();
        var b = v.Press(3, 30, 10);
        Check(a.Gesture != b.Gesture && b.Gesture != 0 && v.Held(1), "reused a gesture");
        foreach (ulong ticket in new[] { 0UL, a.Gesture, foreign.Gesture })
            Check(!v.Release(3, 30, 10, ticket).Activated && v.Held(1), "late release stole a new press");
        Check(v.Press(3, 30, 10).Status == UiStatus.Stale, "duplicate down replaced a press");
        Check(v.Release(3, 30, 10, b.Gesture).Activated && other.Release(3, 30, 10, foreign.Gesture).Activated,
              "correct gesture did not activate");
        Check(!v.Release(3, 30, 10, b.Gesture).Activated, "gesture replay");
        ulong version = 2;
        foreach (UiControl changed in new[]
        {
            button with { Enabled = false }, button with { Action = 2 },
            button with { Owner = button.Owner with { World = 2 } },
            button with { Owner = button.Owner with { Instance = 2 } },
            button with { Owner = button.Owner with { Generation = 2 } },
            button with { Owner = button.Owner with { Key = Key + 1 } },
            button with { Owner = button.Owner with { Source = Source("18") } },
            button with { InnerClip = new(0, 0, 10, 10) }
        })
        {
            v.Press(4, 20, 15);
            Show(v, Frame(version++), changed);
            Check(!v.Held(1), "a replaced control kept the old press");
            Show(v, Frame(version++), button);
            var stale = v.Release(4, 20, 15);
            Check(stale.Consumed && !stale.Activated, "cancelled release leaked through a replacement");
            Click(v, 20, 15, 1);
        }
        v.Press(4, 20, 15);
        Show(v, Frame(version++), button, Button(80, 2) with { Input = UiInput.Block });
        Show(v, Frame(version++), button);
        Check(!v.Release(4, 20, 15).Activated, "temporarily covered press came back");
        v.Press(4, 20, 15);
        Show(v, Frame(version++, 2), button);
        Check(!v.Release(4, 20, 15).Activated, "rebound press activated");
        v.Press(4, 20, 15);
        Show(v, Frame(version++, 2) with { TargetGeneration = 2 }, button);
        Check(!v.Release(4, 20, 15).Activated, "device recovery retained a press");
        v.Press(3, 20, 15);
        v.Press(4, 20, 15);
        Check(!v.Release(4, 80, 15).Activated && v.Held(1) && v.Release(3, 20, 15).Activated,
              "pointer isolation failed");
        Check(v.Press(64, 20, 15).Status == UiStatus.InvalidArgument, "invalid pointer");
    }

    private static void JointLayout(byte[] declarations)
    {
        const string root = "c300000000000037";
        const string panel = """
        {"schemaVersion":1,"guid":"c300000000000037","type":"UI","key":"buttons","children":[
          {"localId":"1","type":"Panel","layout":{"width":100,"height":60},"children":[
            {"localId":"2","type":"Button","action":"tap","layout":{"height":40}}
          ]}
        ]}
        """;
        const string ids = """
        {"events":[{"allocate":"c300000000000037","key":"test:buttons","locals":["1","2"]}]}
        """;
        string project = $$"""
        {"namespace":"test","assetRoots":["Assets"],"identityFiles":["assets.ids.json"],
         "declarations":{"path":"types.json","version":{{Catalog.Version}},"sha256":"{{Catalog.Digest}}"} }
        """;
        var files = new Dictionary<string, ReadOnlyMemory<byte>>
        {
            ["nova.project.json"] = Encoding.UTF8.GetBytes(project),
            ["assets.ids.json"] = Encoding.UTF8.GetBytes(ids),
            ["Assets/buttons.json"] = Encoding.UTF8.GetBytes(panel),
            ["types.json"] = declarations
        };
        var catalog = new FieldCatalog(declarations, JsonElement.Parse(project).GetProperty("declarations"));
        var graph = new AssetGraph(files, catalog);
        using var session = new UiSession();
        var view = new UiViewport();
        int calls = 0;
        UiAction[] actions = [UiAction.Invoke("tap", 3, id => { if (id == 2) ++calls; })];
        UiFrame Request(ulong n) => Frame(n, n < 7 ? 1UL : 2UL) with
        {
            Scale = 1.5f, Safe = new(2, 4, 0, 0), Theme = new(Padding: 6)
        };
        UiSnapshot Layout(ulong n, bool enabled = true) => session.Prepare(graph, root, Request(n),
            [new(2, Local: new(Padding: 5), InstanceStyle: new(Padding: 3), Enabled: enabled,
                 Horizontal: UiAlign.Stretch, Wrap: true)], actions);
        UiControl Skin(UiSnapshot layout)
        {
            var row = layout.Rows[1];
            var owner = new UiOwner(7, row.Instance, row.LocalId, row.Generation, Key);
            return UiControl.FromRow(layout, 1, owner, [new(UiPaintSlot.Background, row.Bounds)]);
        }
        UiDisplay Join(UiSnapshot layout) => view.Prepare(Request(layout.Version), [Skin(layout)], session, layout);

        var old = Layout(1);
        Check(old.Origins[1].Wrap && old.Origins[1].MeasureWidth == (100 - 2 * 6 - 2 * 3) * 1.5f,
              "did not preserve the original wrapped text measurement");
        Check(view.Present(Join(old), 1, true) == UiStatus.Ok, "initial joint receipt");
        var rect = view.Shown!.Commands.Single().Pixels;
        Check(session.Shown!.Submission == 1 && session.HitTest(rect.X, rect.Y).Action == 3 &&
              view.HitTest(rect.X, rect.Y).Action == 3, "native and managed display disagree");
        Check(!session.InvokeAt(rect.X + rect.Width, rect.Y) && view.HitTest(rect.X + rect.Width, rect.Y).Action == 0,
              "shared right edge leaked");
        view.Press(1, rect.X, rect.Y);
        var failed = Layout(2, false);
        Check(view.Present(Join(failed), 0, false) == UiStatus.NotPresented &&
              session.Present(failed, 2, true) == UiStatus.Stale, "unsubmitted native layout later published");
        Check(view.Present(Join(Layout(3, false)), 3, false) == UiStatus.NotPresented &&
              view.Shown.Frame.Version == 1 && session.Shown.Version == 1 &&
              view.Release(1, rect.X, rect.Y).Activated, "failed joint presentation replaced the old binding");
        var mixed = Layout(4);
        Reject(UiStatus.Stale, () => view.Prepare(Request(4), [Skin(old)], session, mixed));
        Check(session.Present(mixed, 4, true) == UiStatus.Stale, "mixed layout remained pending");
        Check(view.Present(Join(Layout(5, false)), 5, true) == UiStatus.Ok &&
              session.HitTest(rect.X, rect.Y).Input == UiInput.Block &&
              view.HitTest(rect.X, rect.Y).Input == UiInput.Block, "disabled native row still active");
        Check(view.Present(Join(Layout(6)), 6, true) == UiStatus.Ok, "failed to restore the native row");
        view.Invalidate();
        Check(!session.InvokeAt(rect.X, rect.Y) && view.HitTest(rect.X, rect.Y).Status == UiStatus.Stale,
              "invalidated UI kept a live route");
        Check(view.Present(Join(Layout(7)), 7, true) == UiStatus.Ok, "recovery did not publish");
        var late = Join(Layout(8));
        var next = Layout(9);
        Check(view.Present(late, 8, true) == UiStatus.Stale && session.Shown.Version == 7 &&
              view.Shown.Frame.Version == 7, "superseded native layout published the wrong skin");
        Check(view.Present(Join(next), 9, true) == UiStatus.Ok && session.InvokeAt(rect.X, rect.Y) && calls == 1,
              "recovered native action failed");
        session.Invalidate();
        Check(view.HitTest(rect.X, rect.Y).Status == UiStatus.Stale, "external invalidation kept the old skin live");
    }

    public static void Main(string[] args)
    {
        Receipts();
        Skins();
        Geometry();
        Captures();
        bool jointLayout = args.Length != 0;
        if (jointLayout) JointLayout(File.ReadAllBytes(args[0]));
        Console.WriteLine(JsonSerializer.Serialize(new { checks, geometrySamples = 21000, jointLayout, steps = Steps }));
    }
}
