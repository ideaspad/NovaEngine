using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Text.Encodings.Web;
using System.Text.Json;
using Nova.Assets;
using Nova.Composition;
using Nova.Ui;

// A synthetic presentation receipt tests routing only. No device, window or GPU.
Console.OutputEncoding = new UTF8Encoding(false);
const string panelId = "c300000000000024";
const string family = "Microsoft YaHei UI";
string text = args[0];
int width = int.Parse(args[1]), size = int.Parse(args[2]), split = int.Parse(args[3]);
if (text.Length is < 2 or > 24 || text.Any(ch => ch < 0x4e00 || ch > 0x9fff) ||
    split <= 0 || split >= text.Length || size is < 8 or > 32 || width <= 0 || width >= 800)
    throw new ArgumentException("Use 2–24 basic CJK characters, a smaller positive split and a narrow box.");
var types = File.ReadAllBytes("types.json");
var typeHash = Convert.ToHexStringLower(SHA256.HashData(types));
var report = new List<object>();
var routes = new List<ulong>();
using var session = new UiSession();

void Check(bool value, string message)
{
    if (!value) throw new Exception(message);
}

AssetGraph Graph(string[] chunks, int boxWidth)
{
    var children = chunks.Select((chunk, i) => new {
        localId = (i + 2).ToString(), type = "Text", text = chunk,
        layout = new { x = 0, y = i * 2 * size, width = boxWidth }
    }).ToArray();
    var ledger = new { events = new[] { new {
        allocate = panelId, key = "game:shop/panel",
        locals = Enumerable.Range(1, chunks.Length + 1).Select(i => i.ToString()).ToArray()
    } } };
    var ui = new { schemaVersion = 1, guid = panelId, key = "shop/panel", type = "UI",
        children = new[] { new { localId = "1", type = "Button", action = "claim",
            layout = new { x = 8, y = 8, width = boxWidth, height = 512 }, children } } };
    var project = new { @namespace = "game", assetRoots = new[] { "assets" },
        identityFiles = new[] { "assets.ids.json" },
        declarations = new { path = "types.json", version = 1, sha256 = typeHash },
        groups = new { startup = new[] { "game:shop/panel" } } };
    return PreviewLoader.Decode(new Dictionary<string, ReadOnlyMemory<byte>> {
        ["assets.ids.json"] = JsonSerializer.SerializeToUtf8Bytes(ledger),
        ["nova.project.json"] = JsonSerializer.SerializeToUtf8Bytes(project),
        ["types.json"] = types,
        ["assets/panel.json"] = JsonSerializer.SerializeToUtf8Bytes(ui)
    });
}

byte[]? baseline = null;
void Trial(ulong tick, string name, int boxWidth, bool wrap, bool manual, bool reject, ulong expectedShown)
{
    string[] chunks = manual ? text.Chunk(split).Select(c => new string(c)).ToArray() : [text];
    var graph = Graph(chunks, boxWidth);
    var bindings = chunks.Select((_, i) => new UiBinding((ulong)i + 2, Wrap: wrap)).ToArray();
    var layout = session.Prepare(graph, panelId, new UiFrame(41, tick, tick, 1, 960, 540,
        Theme: new UiStyle(0xffffffff, family, size, 400)), bindings,
        [UiAction.Invoke("claim", tick + 1000, id => { Check(id == 1, "wrong local id"); routes.Add(tick); })]);
    Check(layout.Rows.Count == chunks.Length + 1 && string.Concat(layout.Origins.Skip(1).Select(x => x.Text)) == text,
          "source text or node count changed");
    var rows = layout.Rows.Skip(1).Select(r => new {
        r.Lines, r.TextWidth, r.TextHeight, r.Bounds.Width, r.Bounds.Height, r.Fallbacks
    }).ToArray();
    Check(rows.All(r => r.Width > 0 && r.Height > 0) && rows.Sum(r => r.Height) < 512 &&
          rows.Any(r => r.Lines > 1) == reject, "layout did not meet expected geometry");
    PaintFrame? frame = null;
    string? exception = null;
    try { frame = Composer.Build(layout, 960, 540, [], []); }
    catch (NotSupportedException e) when (reject && e.Message.Contains("Expected one line"))
    { exception = e.GetType().Name + ": " + e.Message; }
    Check(reject == (frame == null), "unexpected composition outcome");
    string? maskSha = null;
    bool? cropConfirmed = null;
    int? inkPixels = null;
    if (frame != null)
    {
        Check(frame.Glyphs.Count == chunks.Length && frame.Glyphs.All(g => g.Coverage.Any(a => a != 0)),
            "empty glyph output");
        byte[] masks = frame.Glyphs.SelectMany(g => g.Coverage).ToArray();
        maskSha = Convert.ToHexStringLower(SHA256.HashData(masks));
        inkPixels = masks.Count(a => a != 0);
        if (name == "wide") baseline = masks;
        if (name == "recovered") Check(baseline != null && masks.SequenceEqual(baseline), "recovery differs");
        if (name == "narrowNoWrap")
        {
            var g = frame.Glyphs.Single();
            Check(g.Width == boxWidth && rows.Single().TextWidth > boxWidth && baseline != null,
                  "expected overflowing unwrapped text");
            Check(Enumerable.Range(0, g.Height).All(y => g.Coverage.AsSpan(y * boxWidth, boxWidth)
                    .SequenceEqual(baseline!.AsSpan(y * 800, boxWidth))) &&
                  baseline!.Where((a,i) => i % 800 >= boxWidth).Any(a => a != 0), "expected cropped mask");
            cropConfirmed = true;
        }
        if (manual) Check(rows.All(r => r.TextWidth <= r.Width) &&
            frame.Glyphs.Select(g => g.Y).Distinct().Count() == chunks.Length, "split still overflows");
    }
    var receipt = frame != null ? frame.Present(session, tick, true) : session.Present(layout, tick, false);
    Check(receipt == (reject ? UiStatus.NotPresented : UiStatus.Ok), "unexpected receipt");
    var shown = session.Shown?.Version;
    Check(shown == expectedShown && session.HitTest(10,10).Action == expectedShown + 1000 &&
          session.InvokeAt(10,10) && routes.Count == (int)tick && routes[^1] == expectedShown,
          "wrong callback after simulated receipt");
    report.Add(new { name, tick, boxWidth, wrap, chunks, rows, exception, masks = frame?.Glyphs.Count,
                     maskSha, inkPixels, cropConfirmed, quads = frame?.Quads.Length, simulatedReceipt = receipt.ToString(),
                     shown, callback = routes[^1] });
}
Trial(1, "wide", 800, true, false, false, 1);
Trial(2, "narrowWrap", width, true, false, true, 1);
Trial(3, "recovered", 800, true, false, false, 3);
Trial(4, "narrowNoWrap", width, false, false, false, 4);
Trial(5, "explicitRows", width, true, true, false, 5);
string hardBreakStatus;
try
{
    GlyphRaster.Render([new GlyphRequest(text.Insert(split, "\n"), family, "zh-CN", size, 400, 800, 512)]);
    hardBreakStatus = "accepted";
}
catch (GlyphException e) { hardBreakStatus = e.Status.ToString(); }
Check(hardBreakStatus == "Invalid", "direct glyph path changed");
Console.WriteLine(JsonSerializer.Serialize(new {
    cpuOnly = true, simulatedReceipts = true, text, family, size, width, split, hardBreakStatus,
    os = Environment.OSVersion.VersionString, runtime = Environment.Version.ToString(), report
}, new JsonSerializerOptions { WriteIndented = true, Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping }));
