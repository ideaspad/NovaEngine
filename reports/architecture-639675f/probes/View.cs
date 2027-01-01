using System;
using System.IO;
using System.Linq;
using System.Text.Json.Nodes;
using Nova.Assets;

// Test-only hooks in an external copy of StarlightCode. The original game methods are unchanged.
internal static partial class Play
{
    internal sealed partial class Session
    {
        static void Require(bool ok) { if (!ok) throw new InvalidDataException("Unexpected probe result"); }

        private static Paint Frame(Preview p, uint message = 0, int x = 0, int y = 0)
        {
            var active = p.Active;
            if (message != 0)
            {
                var input = active.display.Send(message, x, y);
                Require(input.Injected == 1 && input.Message == message &&
                    (message == KeyDown ? input.Key == x : (input.X == x && input.Y == y)));
                if (message == KeyDown && x == OpenAgain)
                {
                    var replacement = p.Reopen(input, true);
                    var receipt = replacement.Receipt;
                    Require(receipt.Status == 0 && receipt.Submitted == 1 && receipt.Presented == 1 &&
                            receipt.Readback == 1 && receipt.Records > 0);
                    Require(p.Error == null);
                    return replacement.Paint;
                }
                Require(active.Input(p.Panel, input));
            }
            return active.DrawFrame(p.Panel, 0, true).Paint;
        }

        internal static void ReloadGame(string tag, string project, string replacement)
        {
            var loader = new PreviewLoader(project);
            using var display = new Display(false);
            using var p = new Preview(project, display, loader, loader.Prepare());
            Frame(p);
            Frame(p, Down, 220, 262);
            Frame(p, Up, 220, 262);
            var old = p.Active;
            Require(old.shop.Grants == 1 && old.shop.Bursts == 1);
            File.Copy(replacement, Path.Combine(project, "assets", "scene.json"), true);
            Frame(p, KeyDown, (int)Reload);
            var after = p.Active;
            var fault = after.reloadFault?.Code ?? "ok";
            Console.WriteLine($"{tag} F5 {fault} same={ReferenceEquals(old, after)} grants={after.shop.Grants} " +
                $"16={after.shop.Left.View.Opacity} 17={after.shop.Right.View.Opacity}");
            Require(ReferenceEquals(old, after) && after.shop.Grants == 1);
            if (tag == "B")
            {
                Require(fault == "reload_scope" && after.shop.Left.View.Opacity == .625f);
                Frame(p, KeyDown, (int)OpenAgain);
                after = p.Active;
                Console.WriteLine($"B F6 same={ReferenceEquals(old, after)} grants={after.shop.Grants} " +
                    $"16={after.shop.Left.View.Opacity} 17={after.shop.Right.View.Opacity}");
                Require(!ReferenceEquals(old, after) && after.shop.Grants == 0 && after.shop.Left.View.Opacity == .5f);
            }
            else Require(fault == "ok" && after.shop.Right.View.Opacity == (tag == "E" ? .75f : .375f));
            if (tag == "E")
            {
                // Separate follow-up, after the original scope and progress assertions.
                string path = Path.Combine(project, "assets", "sword.json");
                var template = JsonNode.Parse(File.ReadAllBytes(path))!;
                template["children"]![0]!["components"]![0]!["fields"]!["opacity"] = .875;
                File.WriteAllText(path, template.ToJsonString());
                Frame(p, KeyDown, (int)OpenAgain);
                var game = p.Active.shop;
                Console.WriteLine($"E new-template F6 16={game.Left.View.Opacity} 17={game.Right.View.Opacity}");
                Require(game.Left.View.Opacity == .875f && game.Right.View.Opacity == .875f);
            }
        }

        private static byte[] Formal(Display display, Paint paint)
        {
            var commands = paint.Quads;
            CheckDraw(display.Draw(commands), commands.Length, true);
            return (byte[])display.Pixels.Clone();
        }

        // Within a single skin, move one contiguous caption before the second button.
        // All geometry, masks, colors, inputs and draw counts stay unchanged.
        private static byte[] Earlier(Preview preview, Paint paint, byte[] reference)
        {
            var active = preview.Active;
            var display = active.display;
            var list = active.art.Compose(paint, active.shop, active.mode, 0, 0, active.feedback);
            CheckDraw(display.Draw(list), list.Length, true);
            Require(reference.AsSpan().SequenceEqual(display.Pixels));
            var label = active.art.Labels.Single(g => paint.Layout.Rows[(int)g.Row].LocalId == 164);
            int start = label.FirstQuad, n = label.QuadCount;
            int button = Array.FindIndex(list, q => q.Row < paint.Layout.Rows.Count &&
                paint.Layout.Rows[(int)q.Row].LocalId == 17);
            Require(button >= 0 && button < start && n > 0 &&
                list.Skip(start).Take(n).All(q => q.Row == label.Row));
            var moved = list.Take(button).Concat(list.Skip(start).Take(n))
                .Concat(list.Skip(button).Take(start - button)).Concat(list.Skip(start + n)).ToArray();
            Require(list.Length == moved.Length);
            CheckDraw(display.Draw(moved), moved.Length, true);
            return (byte[])display.Pixels.Clone();
        }

        internal static void Overlap(string project, int rightX)
        {
            string path = Path.Combine(project, "assets", "panel.json");
            var ui = JsonNode.Parse(File.ReadAllBytes(path))!;
            var buttons = ui["children"]!.AsArray();
            buttons[1]!["layout"]!["x"] = rightX;
            var title = buttons[0]!["children"]!.AsArray().Single(x => x!["type"]!.ToString() == "Text")!;
            void Set(string value)
            {
                title["text"] = value;
                File.WriteAllText(path, ui.ToJsonString());
            }
            // Only the first button's text changes. Compare two clean opens, no hover or feedback.
            Set("左卡");
            byte[] art0, formal0, earlier0;
            using var display = new Display(false);
            using (var p = Open())
            {
                var paint = Frame(p);
                art0 = (byte[])display.Pixels.Clone();
                earlier0 = Earlier(p, paint, art0);
                formal0 = Formal(display, paint);
            }
            Set("原卡");
            using var q = Open();
            var next = Frame(q);
            byte[] art1 = (byte[])display.Pixels.Clone();
            var earlier1 = Earlier(q, next, art1);
            var formal1 = Formal(display, next);
            void Save(string name, byte[] data)
            {
                File.WriteAllBytes(Path.Combine(Path.GetDirectoryName(project)!, name + ".rgba"), data);
            }
            if (rightX == 240)
            {
                Save("skin0", art0); Save("skin1", art1);
                Save("earlier0", earlier0); Save("earlier1", earlier1);
                Save("formal0", formal0); Save("formal1", formal1);
            }
            if (rightX == 660) Save("normal", art0);
            static bool Different(byte[] a, byte[] b, int i) =>
                !a.AsSpan(i*4, 4).SequenceEqual(b.AsSpan(i*4, 4));
            int skin = 0, formal = 0, formalTotal = 0, all = 0, pos = -1, ink = 0, opaque = 0, full = 0;
            int reordered = 0, changed = 0, orderOutside = 0;
            var left = q.Active.art.Labels.Single(g => next.Layout.Rows[(int)g.Row].LocalId == 164);
            var right = q.Active.art.Labels.Single(g => next.Layout.Rows[(int)g.Row].LocalId == 174);
            static byte Alpha(Showcase.ButtonLabel label, int i)
            {
                int x = i % Display.Width - label.X, y = i / Display.Width - label.Y;
                return x < 0 || x >= label.Width || y < 0 || y >= label.Height
                    ? (byte)0 : label.Coverage[y * label.Width + x];
            }
            for (int i = 0; i < art0.Length / 4; ++i)
            {
                bool diff = Different(art0, art1, i);
                bool other = Different(formal0, formal1, i);
                bool earlier = Different(earlier0, earlier1, i);
                bool order = Different(art1, earlier1, i);
                if (earlier) ++changed;
                if (diff) ++all;
                if (other) ++formalTotal;
                if (!(diff || other || earlier || order)) continue;
                if (q.Panel.Hit(i % Display.Width, i / Display.Width) != 17)
                {
                    if (order) ++orderOutside;
                    continue;
                }
                if (earlier) ++reordered;
                if (diff)
                {
                    ++skin;
                    int coverage = Alpha(left, i);
                    if (coverage > 0 && Alpha(right, i) == 0)
                    {
                        ++ink;
                        if (coverage == 255) ++opaque;
                        if (coverage > full || (coverage == full && i % Display.Width > pos % Display.Width))
                        { full = coverage; pos = i; }
                    }
                }
                if (other) ++formal;
            }
            Console.WriteLine($"caption x={rightX} changed={all} hit17={skin} formalChanges={formalTotal} formalHit17={formal} leftInk={ink} opaque={opaque}");
            Console.WriteLine($"earlier x={rightX} changed={changed} hit17={reordered} orderOutside17={orderOutside}");
            Require(changed == all - skin && reordered == 0 && orderOutside == 0);
            Require(formalTotal > 0 && formal == 0 && (rightX == 240 ? opaque > 0 : skin == 0));
            if (pos >= 0)
            {
                Frame(q); // Re-present the play skin before clicking.
                Require(art1.AsSpan().SequenceEqual(display.Pixels));
                int x = pos % Display.Width, y = pos / Display.Width;
                Require(q.Panel.Hit(x, y) == 17 && Alpha(right, pos) == 0);
                Frame(q, Down, x, y);
                Frame(q, Up, x, y);
                var game = q.Active.shop;
                if (rightX == 240)
                {
                    Save("click", display.Pixels);
                    Console.WriteLine($"pixel {Convert.ToHexString(art1.AsSpan(pos * 4, 4))} rightGlyph={Alpha(right, pos)}");
                }
                Console.WriteLine($"click ({x},{y}) alpha={full} claimed16={game.Left.Claimed} claimed17={game.Right.Claimed} grants={game.Grants}");
                Require(!game.Left.Claimed && game.Right.Claimed && game.Grants == 1);
            }

            Preview Open()
            {
                var loader = new PreviewLoader(project);
                return new Preview(project, display, loader, loader.Prepare());
            }
        }

        internal static void Main(string[] args)
        {
            foreach (var tag in new[] { "A", "B", "E" })
            {
                string root = Path.Combine(args[0], tag);
                ReloadGame(tag, root, Path.Combine(args[1], tag + "-project", "assets", "scene.json"));
            }
            foreach (int x in new[] { 660, 300, 270, 240 })
                Overlap(Path.Combine(args[0], "overlap"), x);
        }
    }
}
