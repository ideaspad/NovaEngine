#nullable enable
using System;
using System.Collections.Generic;
using System.Security.Cryptography;
using System.Text.Json;
using Nova.Assets;
using Nova.Composition;
using Nova.Ui;

namespace Nova.Play;

/// <summary>One clickable label. The window host owns the display and the receipt.</summary>
public sealed class TextCase : IDisposable
{
    public const string Label = "完成任务领取奖励";
    public const string Family = "Microsoft YaHei UI";
    public const uint Background = 0x14283cff;
    public const ulong StableAction = 1000;
    public const string Panel = "c300000000000024";
    private readonly byte[] types;
    private readonly int viewportWidth, viewportHeight;
    private PaintFrame? candidate;
    public UiSession Session { get; } = new();
    public int Clicks { get; private set; }
    public ulong LastActionTick { get; private set; }

    public TextCase(byte[] types, int viewportWidth = 960, int viewportHeight = 540)
    {
        this.types = (byte[])types.Clone();
        this.viewportWidth = viewportWidth;
        this.viewportHeight = viewportHeight;
    }

    internal static AssetGraph Decode(byte[] types, object[] children, string[] ids)
    {
        var ledger = new { events = new[] { new { allocate = Panel, key = "starport:controls/label", locals = ids } } };
        var ui = new { schemaVersion = 1, guid = Panel, key = "controls/label", type = "UI", children };
        var project = new { @namespace = "starport", assetRoots = new[] { "Assets" },
            identityFiles = new[] { "assets.ids.json" },
            declarations = new { path = "types.json", version = 1, sha256 = Convert.ToHexStringLower(SHA256.HashData(types)) },
            groups = new { startup = new[] { "starport:controls/label" } } };
        return PreviewLoader.Decode(new Dictionary<string, ReadOnlyMemory<byte>> {
            ["assets.ids.json"] = JsonSerializer.SerializeToUtf8Bytes(ledger),
            ["nova.project.json"] = JsonSerializer.SerializeToUtf8Bytes(project),
            ["types.json"] = types,
            ["Assets/label.json"] = JsonSerializer.SerializeToUtf8Bytes(ui)
        });
    }

    public PaintFrame Prepare(ulong tick, int width, string family = Family, int height = 128,
                              string text = Label, float size = 24, bool wrap = true, float scale = 1,
                              UiInsets safe = default, float padding = 0, bool stretch = false,
                              int? textWidth = null, bool stableAction = false)
    {
        var label = new { localId = "2", type = "Text", text, layout = new { width = textWidth ?? width } };
        var button = new { localId = "1", type = "Button", action = "claim",
            layout = new { x = 8, y = 8, width, height }, children = new[] { label } };
        var graph = Decode(types, [button], ["1", "2"]);
        var frame = new UiFrame(41, tick, tick, 1, viewportWidth, viewportHeight, scale, safe,
                                new UiStyle(0xffffffff, family, size, 400));
        var layout = Session.Prepare(graph, Panel, frame, [
            new(1, Local: new UiStyle(Background), Clip: true),
            new(2, Local: new UiStyle(Padding: padding), Wrap: wrap,
                Horizontal: stretch ? UiAlign.Stretch : UiAlign.Start)
        ], [UiAction.Invoke("claim", stableAction ? StableAction : StableAction + tick, id => {
            if (id != 1) throw new InvalidOperationException("Action owner changed.");
            ++Clicks;
            LastActionTick = tick;
        })]);
        candidate = Composer.Build(layout, viewportWidth, viewportHeight, [], []);
        return candidate;
    }

    public UiStatus Present(ulong submission, bool presented)
    {
        if (candidate == null) return UiStatus.Stale;
        var status = candidate.Present(Session, submission, presented);
        if (status is UiStatus.Ok or UiStatus.NotPresented) candidate = null;
        return status;
    }

    public bool FocusAndClick(float x, float y)
    {
        int before = Clicks;
        var results = Session.Process(UiEvent.Press(1, x, y), UiEvent.Release(1, x, y));
        return results[0].Status == UiStatus.Ok && results[1].Status == UiStatus.Ok &&
               results[1].Hit.Row == 0 && results[1].Hit.Action != 0 && Session.Focused == 0 && Clicks == before + 1;
    }

    // Pick a covered pixel after parent clipping. The mask retains the whole paragraph.
    public static (int X, int Y) InkPoint(PaintFrame frame, int lineIndex)
    {
        GlyphMask mask = frame.Glyphs[0];
        GlyphLine line = mask.Lines[lineIndex];
        int x = 0, y = 0;
        uint maximum = 0;
        foreach (var q in frame.Commands)
        {
            float local = q.Y + 0.5f - mask.Y;
            if (q.Row != mask.Row || local < line.Top || local >= line.Top + line.Height ||
                (q.Rgba & 255) <= maximum) continue;
            maximum = q.Rgba & 255;
            x = q.X;
            y = q.Y;
        }
        if (maximum == 0) throw new InvalidOperationException("No visible ink in this line.");
        return (x, y);
    }

    // Straight alpha over an opaque button in a linear UNORM target.
    public static uint ExpectedRgba(byte alpha)
    {
        uint Channel(int shift)
        {
            uint bg = (Background >> shift) & 255;
            return (bg * (255u - alpha) + 127) / 255 + alpha;
        }
        return Channel(24) << 24 | Channel(16) << 16 | Channel(8) << 8 | 255;
    }

    public void Dispose() => Session.Dispose();
}
