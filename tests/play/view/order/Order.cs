// Compiled alongside the archived View.cs only in the isolated StarlightCode copy.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text.Json;
using System.Text.Json.Nodes;
using Nova.Assets;
using Nova.Composition;

internal static class Order
{
    internal static void Main(string[] args) => Play.Session.CheckOrder(args[0], args[1]);
}

internal static partial class Play
{
    internal sealed partial class Session
    {
        private static readonly JsonSerializerOptions Options = new() { PropertyNamingPolicy = JsonNamingPolicy.CamelCase };

        private static void Write(string root, string name, object data) =>
            File.WriteAllBytes(Path.Combine(root, name + ".json"), JsonSerializer.SerializeToUtf8Bytes(data, Options));

        private static void SetTitle(string project, int rightX, string text)
        {
            string file = Path.Combine(project, "assets", "panel.json");
            var rows = JsonNode.Parse(File.ReadAllBytes(file))!["children"]!.AsArray();
            rows[1]!["layout"]!["x"] = rightX;
            rows[0]!["children"]!.AsArray().Single(n => n!["localId"]!.ToString() == "164")!["text"] = text;
            File.WriteAllText(file, rows.Root.ToJsonString());
        }

        // The archived skin emitted both captions at the end, left then right.
        // Reinsert precisely that one block. Retain every other command in order.
        private static PaintQuad[] Late(Showcase skin, Paint paint, PaintQuad[] commands)
        {
            var left = skin.Labels.Single(g => paint.Layout.Rows[(int)g.Row].LocalId == 164);
            var right = skin.Labels.Single(g => paint.Layout.Rows[(int)g.Row].LocalId == 174);
            int first = left.FirstQuad, n = left.QuadCount, end = right.FirstQuad;
            int button = Array.FindIndex(commands, q => q.Row < paint.Layout.Rows.Count &&
                paint.Layout.Rows[(int)q.Row].LocalId == 17);
            Require(n > 0 && first + n == button && button < end &&
                    commands.Skip(first).Take(n).All(q => q.Row == left.Row));
            return [.. commands[..first], .. commands[button..end], .. commands[first..button], .. commands[end..]];
        }

        private static void SaveCommands(string file, PaintQuad[] commands) =>
            File.WriteAllBytes(file, MemoryMarshal.AsBytes(commands.AsSpan()));

        // Uses the real data reader, UI, effects and font rasterizer. No Display or presentation.
        private static void Cpu(string project, string root, bool candidate)
        {
            var loader = new PreviewLoader(project);
            var initial = loader.Prepare();
            using var game = new Shop(initial.Graph, Cards.Catalog(initial.Read), () => loader.Verify(initial));
            using var panel = new Panel();
            var skin = new Showcase();
            foreach (bool effects in new[] { false, true })
            {
                var paint = panel.Prepare(initial.Graph, game, deltaUs: effects ? 1000u : 0,
                    leftEvent: effects ? 1ul : 0, rightEvent: effects ? 2ul : 0);
                var commands = skin.Compose(paint, game, 3, 0, 0, "");
                string name = Path.Combine(root, effects ? "effects" : "idle");
                SaveCommands(name + ".quads", commands);
                if (candidate) SaveCommands(name + "-late.quads", Late(skin, paint, commands));
                Require(skin.Stars.Length == (effects ? 24 : 0));
                foreach (var star in skin.Stars)
                    Require(commands.Skip(star.FirstQuad).Take(star.QuadCount).All(q => q.Row == star.Row));
                panel.Present(paint, false);
            }
        }

        private static (int X, int Y) GlyphPoint(Preview p, Paint paint, ulong id)
        {
            var label = p.Active.art.Labels.Single(g => paint.Layout.Rows[(int)g.Row].LocalId == id * 10 + 4);
            for (int i = 0; i < label.Coverage.Length; i++)
            {
                int x = label.X + i % label.Width, y = label.Y + i / label.Width;
                if (label.Coverage[i] == 255 && p.Panel.Hit(x, y) == id &&
                    Convert.ToHexString(p.Active.display.Pixels.AsSpan((y * Display.Width + x) * 4, 4)) == "FFEDC5FF")
                    return (x, y);
            }
            throw new InvalidDataException($"No visible glyph on {id}");
        }

        private static object Published(Panel panel, Paint paint)
        {
            // The candidate's Submission remains zero. Read the accepted snapshot instead.
            var shown = JsonSerializer.SerializeToElement(panel.Snapshot(paint), Options);
            ulong version = shown.GetProperty("version").GetUInt64();
            ulong submission = shown.GetProperty("submission").GetUInt64();
            Require(version == paint.Layout.Version && submission == version && version > 0);
            return new { version, submission };
        }

        private static void Actions(Preview p, string root, Paint paint, byte[] restored)
        {
            var active = p.Active;
            var game = active.shop;
            var log = new List<object>();
            void Send(string stage, uint message, int x, int y, ulong expected)
            {
                var source = Published(p.Panel, paint);
                ulong actual = message == KeyDown ? 0 : p.Panel.Hit(x, y);
                Require(actual == expected);
                var input = active.display.Send(message, x, y);
                Require(input.Injected == 1 && input.Message == message &&
                        (message == KeyDown ? input.Key == x : input.X == x && input.Y == y));
                Require(active.Input(p.Panel, input));
                (paint, var receipt) = active.DrawFrame(p.Panel, 0, true);
                File.WriteAllBytes(Path.Combine(root, stage + ".rgba"), active.display.Pixels);
                log.Add(new { stage, input, expected, actual, source, published = Published(p.Panel, paint),
                              receipt, game.Requests, game.Grants, game.Bursts,
                              left = game.Left.Claimed, right = game.Right.Claimed });
            }
            void ClickBoth(string prefix)
            {
                foreach (ulong id in new[] { 16ul, 17ul })
                {
                    var (x, y) = GlyphPoint(p, paint, id);
                    Send($"{prefix}down{id}", Down, x, y, id);
                    Require(game.Grants == (int)id - 16);
                    Send($"{prefix}up{id}", Up, x, y, id);
                    Require(game.Left.Claimed && game.Right.Claimed == (id == 17) &&
                            game.Grants == (int)id - 15 && game.Requests == game.Grants && game.Bursts == game.Grants);
                }
            }
            ClickBoth("");
            Send("reset", KeyDown, (int)Reset, 0, 0);
            Require(game.Grants == 0 && restored.AsSpan().SequenceEqual(active.display.Pixels));
            ClickBoth("again-");
            Write(root, "actions", log);
        }

        private static void Capture(string project, string root, int rightX)
        {
            using var display = new Display(false);
            byte[] previous = [], previousLate = [];
            for (int index = 0; index < 2; ++index)
            {
                string title = index == 0 ? "左卡" : "原卡";
                SetTitle(project, rightX, title);
                var loader = new PreviewLoader(project);
                using var p = new Preview(project, display, loader, loader.Prepare());
                var active = p.Active;
                var (paint, shown) = active.DrawFrame(p.Panel, 0, true);
                var published = Published(p.Panel, paint);
                var skin = display.Pixels.ToArray();
                var list = active.art.Compose(paint, active.shop, active.mode, 0, 0, active.feedback);
                var late = Late(active.art, paint, list);
                var replay = display.Draw(list);
                CheckDraw(replay, list.Length, true);
                Require(skin.AsSpan().SequenceEqual(display.Pixels));
                var reordered = display.Draw(late);
                CheckDraw(reordered, late.Length, true);
                var wrong = display.Pixels.ToArray();
                var (fresh, restored) = active.DrawFrame(p.Panel, 0, true);
                Require(skin.AsSpan().SequenceEqual(display.Pixels) && active.shop.Requests == 0);
                File.WriteAllBytes(Path.Combine(root, $"skin{index}.rgba"), skin);
                File.WriteAllBytes(Path.Combine(root, $"late{index}.rgba"), wrong);
                File.WriteAllBytes(Path.Combine(root, $"restored{index}.rgba"), display.Pixels);
                var origins = paint.Layout.Origins.Where(o => o.LocalId is 16 or 17 or 164 or 174);
                Write(root, $"draw{index}", new { rightX, title, shown, replay, reordered, restored,
                    published, recovered = Published(p.Panel, fresh), active.art.Labels, origins });
                if (index == 0)
                {
                    previous = skin;
                    previousLate = wrong;
                    continue;
                }
                // Use the actual published hit route, including for pixels affected by the injected fault.
                var pixels = new List<object>();
                for (int i = 0; i < skin.Length; i += 4)
                {
                    bool changed = !skin.AsSpan(i, 4).SequenceEqual(previous.AsSpan(i, 4));
                    bool conflict = !wrong.AsSpan(i, 4).SequenceEqual(previousLate.AsSpan(i, 4));
                    bool moved = !wrong.AsSpan(i, 4).SequenceEqual(skin.AsSpan(i, 4));
                    if (!(changed || conflict || moved)) continue;
                    int x = i / 4 % Display.Width, y = i / 4 / Display.Width;
                    pixels.Add(new { x, y, hit = p.Panel.Hit(x, y), changed, late = conflict, moved });
                }
                Write(root, "hits", pixels);
                Actions(p, root, fresh, skin);
            }
        }

        internal static void CheckOrder(string mode, string root)
        {
            string project = Path.Combine(root, "project");
            foreach (int x in new[] { 660, 300, 270, 240 })
            {
                if (mode == "legacy")
                {
                    Overlap(project, x); // Unmodified historical View.cs
                    continue;
                }
                string dir = Directory.CreateDirectory(Path.Combine(root, x.ToString())).FullName;
                if (mode == "capture") Capture(project, dir, x);
                else
                {
                    Require(mode is "old-cpu" or "new-cpu");
                    SetTitle(project, x, "原卡");
                    Cpu(project, dir, mode == "new-cpu");
                }
            }
        }
    }
}
