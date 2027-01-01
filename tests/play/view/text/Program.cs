#nullable enable
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Text.Encodings.Web;
using System.Text.Json;
using Nova.Composition;
using Nova.Play;
using Nova.Ui;

Console.OutputEncoding = new UTF8Encoding(false);
var types = File.ReadAllBytes(args[0]);
var cases = new List<object>();
using var host = new TextCase(types);

static void Check(bool success, string reason)
{
    if (!success) throw new InvalidOperationException(reason);
}

static string Hash(byte[] bytes) => Convert.ToHexStringLower(SHA256.HashData(bytes));

static int Edge(float x) => (int)Math.Ceiling(x - 0.5);

if (args.Length > 1 && args[1] == "--legacy-glyphs")
{
    var before = host.Prepare(1, 800);
    Check(host.Present(1, true) == UiStatus.Ok, "Old single-line library failed");
    try
    {
        host.Prepare(2, 100);
        throw new Exception("Stale glyph library silently dropped multiline text");
    }
    catch (GlyphException error) when (error.Status == GlyphStatus.Version) { }
    Check(host.Session.Shown?.Version == 1 && host.FocusAndClick(19.5f, 13.5f) &&
          host.LastActionTick == 1, "Stale glyph library published a new action");
    var after = host.Prepare(3, 800);
    Check(host.Present(3, true) == UiStatus.Ok && before.Glyphs[0].Coverage.SequenceEqual(after.Glyphs[0].Coverage),
          "Legacy recovery failed");
    Console.WriteLine(JsonSerializer.Serialize(new { coverage = Hash(after.Glyphs[0].Coverage), error = "Version" }));
    return;
}

GlyphMask Trial(string name, PaintFrame frame, int[] lengths, bool present = true, bool inkEveryLine = true)
{
    var layout = frame.Layout;
    Check(layout.Rows.Count == 2 && frame.Glyphs.Count == 1, "Split or missing label");
    var row = layout.Rows[1];
    var origin = layout.Origins[1];
    var mask = frame.Glyphs[0];
    Check(row.LocalId == 2 && row.Parent == 0 && mask.Row == 1 && row.Kind == UiKind.Text &&
          lengths.Length == row.Lines && mask.Lines.Select(x => x.Length).SequenceEqual(lengths),
          $"Line count or UTF-16 lengths differ in {name}: {string.Join(',', mask.Lines.Select(x => x.Length))}");
    Check(mask.Width * mask.Height == mask.Coverage.Length && mask.Lines[0].Baseline == row.Baseline &&
          Math.Abs(mask.Lines.Sum(x => x.Height) - row.TextHeight) < 0.001f, "Paragraph metrics");
    var alpha = new byte[mask.Coverage.Length];
    var back = frame.Commands[0];
    Check(back.Row == 0 && back.Rgba == TextCase.Background && frame.Commands.Length <= 65536, "Background or budget");
    foreach (var q in frame.Commands[1..])
    {
        Check(q.Guid == 0 && q.Slice == 0 && q.Row == mask.Row && q.Height == 1 && q.Width > 0 &&
              (q.Rgba >> 8) == 0xffffff && (q.Rgba & 255) != 0, "Invalid label command");
        for (int x = q.X; x < q.X + q.Width; ++x)
        {
            Check(x >= mask.X && x < mask.X + mask.Width && q.Y >= mask.Y && q.Y < mask.Y + mask.Height, "Mask overflow");
            int index = (q.Y - mask.Y) * mask.Width + x - mask.X;
            Check(alpha[index] == 0, "Double draw");
            alpha[index] = (byte)q.Rgba;
        }
    }
    int clipped = 0;
    for (int i = 0; i < alpha.Length; ++i)
    {
        int x = i % mask.Width + mask.X, y = i / mask.Width + mask.Y;
        bool inside = x >= Edge(row.Clip.X) && x < Edge(row.Clip.X + row.Clip.Width) &&
                      y >= Edge(row.Clip.Y) && y < Edge(row.Clip.Y + row.Clip.Height);
        if (!inside && mask.Coverage[i] != 0) ++clipped;
        Check(alpha[i] == (inside ? mask.Coverage[i] : 0), "Alpha or clip mismatch");
    }
    Check((clipped > 0) == (name == "clip"), $"Unexpected clipping in {name}");
    ulong before = host.Session.Shown?.Version ?? 0;
    var status = host.Present(layout.Frame, present);
    Check(status == (present ? UiStatus.Ok : UiStatus.NotPresented) &&
          host.Present(layout.Frame, present) == UiStatus.Stale, "Receipt handling");
    ulong shown = present ? layout.Version : before;
    Check(host.Session.Shown?.Version == shown, "Stale display");
    int first = 0;
    float top = 0;
    var hits = new List<object>();
    for (int i = 0; i < mask.Lines.Count; ++i)
    {
        var line = mask.Lines[i];
        Check(line.Start == first && line.Top == top && line.Height >= line.Baseline && line.Baseline > 0 &&
              line.NewlineLength <= line.Length, "Line metrics");
        first += line.Length;
        top += line.Height;
        if (!inkEveryLine && line.Length == line.NewlineLength) continue;
        var (x, y) = TextCase.InkPoint(frame, i);
        byte a = alpha[(y - mask.Y) * mask.Width + x - mask.X];
        Check(a > 0 && host.FocusAndClick(x + 0.5f, y + 0.5f) && host.LastActionTick == shown &&
              host.Session.HitTest(x + 0.5f, y + 0.5f).Action == 1000 + shown, "Focus or routing");
        hits.Add(new { x, y, a, rgba = TextCase.ExpectedRgba(a), host.Clicks, host.LastActionTick });
    }
    Check(first == origin.Text.Length, "Dropped text");
    if (present)
    {
        Check(host.Session.HitTest(back.X, back.Y).Row == 0 &&
              host.Session.HitTest(back.X + back.Width, back.Y).Action == 0 &&
              host.Session.HitTest(back.X, back.Y + back.Height).Action == 0, "Half-open click boundary");
        Check(!host.FocusAndClick(back.X + back.Width, back.Y), "Outside click");
    }
    cases.Add(new { name, layout.Frame, layout.Version, origin.File, origin.Path, origin.Text, origin.Wrap,
        origin.MeasureWidth, row.LocalId, row.TextWidth, row.TextHeight, row.Fallbacks, row.Clip, mask.X, mask.Y,
        mask.Width, mask.Height, mask.Lines, clipped, coverage = Hash(mask.Coverage), visible = Hash(alpha),
        ink = alpha.Count(x => x != 0), quads = frame.Commands.Length, receipt = status.ToString(), shown, hits });
    return mask;
}

var wide = Trial("wide", host.Prepare(1, 800), [8]);
var two = Trial("two", host.Prepare(2, 100), [4, 4]);
var three = Trial("three", host.Prepare(3, 74), [3, 3, 2]);
var restored = Trial("restore", host.Prepare(4, 100), [4, 4]);
Check(restored.Coverage.SequenceEqual(two.Coverage), "Width recovery");
Trial("failed", host.Prepare(5, 74), [3, 3, 2], present: false);
var clipped = Trial("clip", host.Prepare(6, 74, height: 77), [3, 3, 2]);
Check(clipped.Coverage.SequenceEqual(three.Coverage), "Clip changed paragraph");
var fallback = host.Prepare(7, 100, "Segoe UI");
Check(fallback.Layout.Rows[1].Fallbacks > 0, "No actual font fallback");
Trial("fallback", fallback, [4, 4]);
Trial("long", host.Prepare(8, 84, text: "完成每日任务领取额外奖励", size: 20), [4, 4, 4]);
var hard = Trial("hard", host.Prepare(9, 100, text: "完成任务\r\n领取奖励", wrap: false), [6, 4]);
Check(hard.Lines[0].NewlineLength == 2 && hard.Coverage.SequenceEqual(two.Coverage), "CRLF line shaping differs");
var blank = Trial("empty", host.Prepare(10, 100, text: "完成\n\n任务\n"), [3, 1, 3, 0], inkEveryLine: false);
Check(blank.Lines[1].NewlineLength == 1, "Empty line lost");
var scaled = Trial("scaled", host.Prepare(11, 100, scale: 1.25f, safe: new UiInsets(4, 6, 7, 9), padding: 2), [4, 4]);
Check(scaled.Width == 120 && scaled.X == 16 && scaled.Y == 18, "Scaled bounds or pixel centers");
var stretch = Trial("stretch", host.Prepare(12, 160, stretch: true, textWidth: 74), [3, 3, 2]);
Check(stretch.Width == 160, "Arranged width must not replace measurement width");
var nowrap = Trial("noWrap", host.Prepare(13, 100, wrap: false), [8]);
for (int y = 0; y < nowrap.Height; ++y)
    Check(nowrap.Coverage.AsSpan(y * 100, 100).SequenceEqual(wide.Coverage.AsSpan(y * 800, 100)), "Legacy crop");
var final = Trial("wideAgain", host.Prepare(14, 800), [8]);
Check(final.Coverage.SequenceEqual(wide.Coverage), "Wide recovery");
try
{
    GlyphRaster.Render([new("完成\n任务", TextCase.Family, "zh-CN", 24, 400, 100, 128)]);
    throw new Exception("Legacy multiline unexpectedly accepted");
}
catch (GlyphException error) when (error.Status == GlyphStatus.Invalid) { }

using var input = new UiSession();
var edit = TextCase.Decode(types, [new { localId = "1", type = "TextInput",
    layout = new { x = 8, y = 8, width = 100, height = 72 } }], ["1"]);
var editable = input.Prepare(edit, TextCase.Panel, new UiFrame(42, 1, 1, 1, 960, 540), [], []);
Check(input.Present(editable, 1, true) == UiStatus.Ok && input.Focus(0) == UiStatus.Ok, "Input focus");
var keyboard = input.ReadControl().Keyboard;
Check(keyboard is { Requested: true, Row: 0, Token: > 0 } && keyboard.Area == new UiRect(8, 8, 100, 72),
      "Keyboard rectangle");
var composing = input.Process(UiEvent.Composition(keyboard.Token, "wan cheng"), UiEvent.Key(UiKey.Enter));
var preview = input.ReadControl(0);
Check(composing.All(x => x.Status == UiStatus.Ok && x.Hit.Action == 0) &&
      preview.Text == "" && preview.Preedit == "wan cheng", "Premature IME commit");
var commit = input.Process(UiEvent.Commit(keyboard.Token, TextCase.Label), UiEvent.Commit(keyboard.Token, "重复"));
var committed = input.ReadControl(0);
Check(commit[0].Status == UiStatus.Ok && commit[1].Status == UiStatus.Stale &&
      committed.Text == TextCase.Label && committed.Preedit == "", "Stale or repeated commit");
var lost = input.Process(UiEvent.Blur(), UiEvent.Commit(committed.Keyboard.Token, "过期"));
Check(!input.ReadControl().Keyboard.Requested && lost[1].Status == UiStatus.Stale, "Late commit");
var fromInput = Trial("commit", host.Prepare(15, 100, text: committed.Text), [4, 4]);
Check(fromInput.Coverage.SequenceEqual(two.Coverage), "Committed label coverage");

// Supplementary code points must not split UTF-16 ranges or alter the following CRLF.
var mixed = Trial("utf16", host.Prepare(16, 200, text: "星🚀港\r\n起飞"), [6, 2]);
Check(mixed.Lines[0].NewlineLength == 2 && mixed.Lines[1].Start == 6, "Surrogate indexing");

var stale = host.Prepare(17, 100);
var changed = stale.Layout.Origins.ToArray();
changed[1] = changed[1] with { MeasureWidth = 74 };
try
{
    Composer.Build(stale.Layout with { Origins = changed }, 960, 540, [], []);
    throw new Exception("Mismatched layout width was accepted");
}
catch (GlyphException error) when (error.Status == GlyphStatus.Invalid) { }
Check(host.Present(17, false) == UiStatus.NotPresented && host.Session.Shown?.Version == 16,
      "Stale layout activated");

// One pointer spans two different display receipts. A changed delegate can be
// published for the same business action without transferring capture to a new action.
object CrossFrame(bool stableAction, bool present)
{
    using var view = new TextCase(types);
    var first = view.Prepare(1, 100, stableAction: stableAction);
    Check(view.Present(1, true) == UiStatus.Ok, "First cross-frame receipt");
    var (x, y) = TextCase.InkPoint(first, 1);
    float px = x + 0.5f, py = y + 0.5f;
    var pressed = view.Session.Process(UiEvent.Press(3, px, py))[0];
    Check(pressed.Status == UiStatus.Ok && pressed.Hit is { Input: UiInput.Receive, Row: 0, Action: 0 } &&
          view.Session.Focused == 0 && view.Clicks == 0, "Press must capture without firing");
    var second = view.Prepare(2, 100, stableAction: stableAction);
    ulong downId = first.Layout.Rows[0].Action, nextId = second.Layout.Rows[0].Action;
    Check((downId == nextId) == stableAction && view.Session.Shown?.Version == 1 &&
          view.Session.HitTest(px, py).Action == downId, "Prepared action leaked before display");
    var receipt = view.Present(2, present);
    ulong shown = present ? 2u : 1u, action = present ? nextId : downId;
    Check(receipt == (present ? UiStatus.Ok : UiStatus.NotPresented) &&
          view.Session.Shown?.Version == shown && view.Session.HitTest(px, py).Action == action,
          "Receipt changed the wrong action");
    var released = view.Session.Process(UiEvent.Release(3, px, py))[0];
    bool accepted = stableAction || !present;
    Check(released.Status == UiStatus.Ok && released.Hit.Action == (accepted ? action : 0) &&
          view.Clicks == (accepted ? 1 : 0) && view.LastActionTick == (accepted ? shown : 0) &&
          (!accepted || view.Session.Focused == 0), "Capture or callback crossed an action boundary");
    Check(view.Session.Process(UiEvent.Release(3, px, py))[0].Hit.Action == 0 &&
          view.Clicks == (accepted ? 1 : 0), "Repeated release fired twice");
    return new { stableAction, x, y, downId, nextId, receipt = receipt.ToString(), shown,
                 released.Hit.Action, view.Clicks, view.LastActionTick };
}

object[] crossFrame = [CrossFrame(true, true), CrossFrame(false, true),
                       CrossFrame(true, false), CrossFrame(false, false)];
Console.WriteLine(JsonSerializer.Serialize(new {
    cpuOnly = true, simulatedReceipts = true, nativeIme = false, keyboardDisplayed = false,
    font = TextCase.Family, os = Environment.OSVersion.VersionString, runtime = Environment.Version.ToString(),
    keyboard, preview.Preedit, committed.Text, host.Clicks, cases, crossFrame
}, new JsonSerializerOptions { WriteIndented = true, Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping }));
