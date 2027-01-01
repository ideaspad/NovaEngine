#if !NOVA_PACK_ONLY
#nullable enable

using System;
using System.Collections.Generic;
using System.Linq;
using Nova.Composition;
using Nova.Ui;

// A play-only stage and button skin. No decorative quad owns a hit target.
// The project's unequal button widths and effect clips still apply.
internal sealed class Showcase
{
    private const uint Cream = 0xffedc5ff, Gold = 0xffcd79ff, Mint = 0x78eadcff;
    private const uint Coral = 0xff9b86ff, Muted = 0xb7bfd0ff;
    private readonly List<PaintQuad> draw = new(16384);
    private readonly Dictionary<GlyphRequest, PaintQuad[]> labels = [];
    private readonly PaintQuad[] landscape;
    // Only actual replies from this shop's two live cards affect retry hints.
    // The global response mode is independent of each card's last reply.
    private readonly HashSet<Card> rejected = new(ReferenceEqualityComparer.Instance);

    internal void Resolved(Card card, bool granted)
    {
        if (granted) rejected.Remove(card);
        else rejected.Add(card);
    }

    internal void ResetResponses() => rejected.Clear();

    internal sealed record ButtonLabel(uint Row, string Text, int X, int Y, int Width, int Height,
                                       uint Rgba, byte[] Coverage, int FirstQuad, int QuadCount)
    {
        // Reserve a pixel around every stroke, including antialiased edge pixels.
        internal bool Protects(int x, int y)
        {
            int u = x - X, v = y - Y;
            if (u < -1 || v < -1 || u > Width || v > Height) return false;
            for (int j = Math.Max(v - 1, 0); j <= Math.Min(v + 1, Height - 1); ++j)
            for (int i = Math.Max(u - 1, 0); i <= Math.Min(u + 1, Width - 1); ++i)
                if (Coverage[j * Width + i] != 0) return true;
            return false;
        }
    }

    internal ButtonLabel[] Labels { get; private set; } = [];
    internal ParticleDraw[] Stars { get; private set; } = [];

    private bool Protected(int x, int y)
    {
        foreach (var label in Labels)
            if (label.Protects(x, y)) return true;
        return false;
    }

    public Showcase()
    {
        Night();
        landscape = draw.ToArray();
    }

    private void Box(int x, int y, int width, int height, uint ink)
    {
        int left = Math.Max(x, 0), top = Math.Max(y, 0);
        int w = Math.Min(x + width, Display.Width) - left;
        int h = Math.Min(y + height, Display.Height) - top;
        if (w > 0 && h > 0) draw.Add(new PaintQuad(0, 0, left, top, w, h, ink, uint.MaxValue));
    }

    private void Facet(int x, int y, int w, int h, int cut, uint ink)
    {
        for (int i = 0; i < cut; i += 2)
        {
            int d = cut - i;
            Box(x + d, y + i, w - d * 2, 2, ink);
            Box(x + d, y + h - i - 2, w - d * 2, 2, ink);
        }
        Box(x, y + cut, w, h - cut * 2, ink);
    }

    private void Star(int x, int y, int size, uint ink)
    {
        Box(x - size, y - 1, 2 * size, 2, ink);
        Box(x - 1, y - size, 2, 2 * size, ink);
        if (size >= 5) Box(x - 2, y - 2, 4, 4, ink);
        if (size >= 9) Box(x - 3, y - 3, 6, 6, ink);
    }

    private void Disk(int x, int y, int radius, uint ink)
    {
        for (int j = -radius; j < radius; j += 2)
        {
            int w = (int)Math.Sqrt(radius * radius - (j + 1) * (j + 1));
            Box(x - w, y + j, 2 * w, 2, ink);
        }
    }

    private void Fade(int start, int end, uint from, uint to)
    {
        for (int y = start; y < end; y += 2)
        {
            uint Channel(int shift)
            {
                int a = (int)(from >> shift) & 255, b = (int)(to >> shift) & 255;
                return (uint)(a + (b - a) * (y - start) / (end - start)) << shift;
            }
            Box(0, y, Display.Width, 2, Channel(24) | Channel(16) | Channel(8) | 255);
        }
    }

    private void Pines(int x, int y, int scale)
    {
        const uint ink = 0x0c1830ff;
        Box(x - scale, y - 16 * scale, 2 * scale, 18 * scale, ink);
        for (int level = 0; level < 4; level++)
            for (int i = 0; i < 5 + level; i++)
            {
                int radius = (1 + i) * scale / 2;
                Box(x - radius, y + (3 * level + i - 18) * scale, 2 * radius, scale, ink);
            }
    }

    private void Night()
    {
        const int shore = 294;
        Fade(0, 132, 0x070f25ff, 0x233160ff);
        Fade(132, 232, 0x233160ff, 0x644d88ff);
        Fade(232, shore, 0x644d88ff, 0xf79e89ff);
        var rng = new Random(412);
        for (int i = 0; i < 240; ++i)
        {
            int x = rng.Next(Display.Width), y = rng.Next(230);
            if (y < 84 && x > 270) continue;
            int size = rng.Next(1, 3);
            if (i % 13 == 0) Star(x, y, rng.Next(3, 7), 0xffedc5df);
            else Box(x, y, size, size, 0xdae6ff90);
        }
        for (int r = 76; r > 26; r -= 8) Disk(470, 193, r, 0xffd7820c);
        Disk(470, 193, 31, 0xffdaa6ff);
        Disk(470, 191, 29, 0xffefc6ff);
        for (int i = 0; i < 34; ++i)
        {
            int y = rng.Next(205, 270);
            Box(rng.Next(940), y, rng.Next(8, 94), 2, 0xffcbac4e);
        }

        // Two ridges and a moonlit lake, on a two-pixel grid.
        for (int x = 0; x < Display.Width; x += 2)
        {
            double distance = Math.Abs(x - 470);
            int first = 244 - (int)(distance * .11 + 21 * Math.Cos(x / 28d) + 4 * Math.Sin(x / 6d));
            int second = 274 - (int)(distance * .09 + 13 * Math.Cos(x / 39d) + 3 * Math.Sin(x / 8d));
            Box(x, first, 2, shore - first, 0x514b7aff);
            Box(x, second, 2, shore - second, 0x2c335aff);
        }
        Fade(shore, 430, 0x584d7fff, 0x101931ff);
        for (int i = 0; i < 160; ++i)
        {
            int y = rng.Next(shore, 390);
            int width = rng.Next(6, 52);
            Box(rng.Next(960), y, width, 1, 0xb6c1e33c);
            if (i % 3 == 0)
                Box(470 + rng.Next(-19, 20) - width / 2, y, width, 2, y < 335 ? 0xffc1a9bc : 0xffb48773);
        }
        for (int x = 0; x < Display.Width; x += 4)
        {
            int shoreY = 398 - (int)(Math.Abs(x - 470) * .15 + 8 * Math.Cos(x / 32d));
            Box(x, shoreY, 4, 430 - shoreY, 0x0c1830ff);
            if ((x < 116 || x > 824) && x % 24 == 0)
                Pines(x, shoreY + 12, rng.Next(3, 8));
        }
        Fade(430, 540, 0x0c1830ff, 0x070d1dff);
        for (int sign = -1; sign <= 1; sign += 2)
        {
            Star(470 + sign * 108, 50, 8, Gold);
            Star(470 + sign * 196, 50, 3, Gold);
            Box(sign > 0 ? 592 : 282, 50, 66, 1, 0xfeb460bb);
        }
        Label("星 辉 商 店", 470, 50, 34, Cream, 700);
    }

    // Cache ink runs relative to their visual centre. Clipped advance and
    // surrounding font whitespace should not skew the two captions.
    private PaintQuad[] Glyphs(string text, int size, uint weight)
    {
        var request = new GlyphRequest(text, "Microsoft YaHei UI", "zh-CN",
                                       size, weight, (text.Length + 1) * size, 2 * size);
        if (!labels.TryGetValue(request, out var runs))
        {
            byte[] mask = GlyphRaster.Render([request])[0];
            var glyphs = new List<PaintQuad>();
            int w = request.Width;
            for (int y = 0; y < request.Height; ++y)
            {
                int x = 0;
                while (x < w)
                {
                    int start = x;
                    byte alpha = mask[y * w + x++];
                    while (x < w && mask[y * w + x] == alpha) ++x;
                    if (alpha != 0)
                        glyphs.Add(new PaintQuad(0, 0, start, y, x - start, 1, alpha, uint.MaxValue));
                }
            }
            int mx = (glyphs.Min(q => q.X) + glyphs.Max(q => q.X + q.Width)) / 2;
            int my = (glyphs[0].Y + glyphs[^1].Y + 1) / 2;
            runs = glyphs.Select(q => q with { X = q.X - mx, Y = q.Y - my }).ToArray();
            labels.Add(request, runs);
        }
        return runs;
    }

    private void Label(string text, int cx, int cy, int size, uint ink, uint weight = 400)
    {
        foreach (var q in Glyphs(text, size, weight))
            draw.Add(q with { X = cx + q.X, Y = cy + q.Y, Rgba = (ink & 0xffffff00) | q.Rgba });
    }

    private static uint Alpha(uint rgba, float opacity) =>
        (rgba & 0xffffff00) | (uint)Math.Round((rgba & 255) * opacity, MidpointRounding.AwayFromZero);

    private void Sword(int cx, int cy, bool dawn, float opacity)
    {
        uint steel = dawn ? 0xffb166ff : 0x67deefff;
        uint shade = dawn ? 0xcf5652ff : 0x4383cbff;
        Disk(cx, cy, 41, Alpha(dawn ? 0xfc8b4021 : 0x62fffa1c, opacity));
        Disk(cx, cy, 32, Alpha(dawn ? 0xfc8b4029 : 0x62fffa22, opacity));
        Star(cx - 46, cy - 14, 6, Alpha(steel, opacity));
        Star(cx + 51, cy + 9, 4, Alpha(steel, opacity));
        Star(cx - 52, cy + 19, 3, Alpha(Cream, opacity));

        // Blade and guard in a rotated lattice. Mirror the two hilts.
        for (int x = -10; x <= 10; ++x)
        for (int y = -10; y <= 10; ++y)
        {
            int u = x - y, v = x + y, distance = Math.Abs(v);
            uint ink = 0;
            if (u is >= -6 and <= 17 && distance <= Math.Min(17 - u, dawn ? 4 : 3))
                ink = v < 0 ? 0xfffdf0ff : v == 0 ? steel : shade;
            if (u is >= -14 and <= -7 && distance <= 1)
                ink = u % 3 == 0 ? Gold : 0xb67850ff;
            if (Math.Abs(u + 15) + distance <= 2) ink = Gold;
            if (Math.Abs(u + 7 - distance / 4) <= 1 && distance <= 7)
                ink = u > -7 ? Cream : 0xe6943fff;
            if (Math.Abs(u + 7) + distance <= 2) ink = steel;
            if (ink != 0) Box(cx + (dawn ? -x : x) * 4 - 2, cy + y * 4 - 2, 4, 4, Alpha(ink, opacity));
        }
    }

    private void Reward(Paint paint, Card card, bool dawn, ulong hover, ulong pressed)
    {
        bool denied = card.Available && rejected.Contains(card);
        var row = paint.Layout.Rows.Single(r => r.LocalId == card.View.Id);
        int x = (int)row.Transform.M02, y = (int)row.Transform.M12;
        int width = (int)row.Bounds.Width, height = (int)row.Bounds.Height;
        int cx = x + width / 2;
        bool focus = hover == card.View.Id, down = focus && pressed == hover;
        uint accent = dawn ? Gold : Mint;
        uint edge = denied ? Coral : focus ? accent : dawn ? 0x99715aff : 0x417489ff;
        Facet(cx - 131, 103, 262, 274, 18, 0x03071d90);
        Facet(cx - 130, 96, 260, 272, 16, edge);
        Facet(cx - 128, 98, 256, 268, 16, dawn ? 0x291e32ffu : 0x102643ffu);
        Facet(cx - 120, 106, 240, 252, 10, dawn ? 0x3b283bffu : 0x163454ffu);
        Facet(cx - 119, 107, 238, 250, 10, dawn ? 0x281e33ffu : 0x11273fffu);
        Box(cx - 28, 96, 56, 2, accent);
        Star(cx, 97, 7, accent);
        Label(dawn ? "朝霞之刃" : "霜月之刃", cx, 126, 18, accent, 700);
        Sword(cx, down ? 187 : focus ? 180 : 184, dawn, card.View.Opacity);

        // Place the rim just outside the published button.
        int border = down ? 4 : focus ? 3 : 1;
        uint rim = !card.Available ? 0x5c6378ff : down ? Cream : denied ? Coral : accent;
        Box(x - border, y - border, width + 2 * border, height + 2 * border, rim);
        if (focus)
        {
            Star(x - 13, y + height / 2, 5, accent);
            Star(x + width + 13, y + height / 2, 5, accent);
        }
        string status = card.Claimed ? "已领取" : card.Pending ? "领取中" : !card.Available ? "暂不可领取"
            : down ? "松开领取" : denied ? "点击重试" : "点击领取";
        Label(status, cx, 330, 16, card.Claimed ? Mint : !card.Available ? Muted : denied ? Coral : Cream);
    }

    // The shared fixture deliberately overlaps an image with its text to
    // exercise blending. For play, cut the original one-texel brush into ruby
    // facets and set the caption alongside. Both still belong to that row's
    // parent button. The formal capture submits Paint.Quads without this step.
    private void Crystal(PaintQuad image, int cx, int cy)
    {
        float alpha = (image.Rgba & 255) / 255f;
        for (int i = 0; i < 12; ++i)
        {
            int radius = Math.Min(i + 1, 12 - i) * 2;
            int y = cy - 12 + 2 * i;
            draw.Add(image with { X = cx - radius, Y = y, Width = 2 * radius, Height = 2 });
            uint light = i < 6 ? 0xffb787abu : 0x742643bbu;
            uint shadow = i < 6 ? 0xcb468dbcu : 0x452956cau;
            Box(cx - radius, y, radius, 2, Alpha(light, alpha));
            Box(cx, y, radius, 2, Alpha(shadow, alpha));
            Box(cx - radius - 1, y, 1, 2, Alpha(0xffdbadff, alpha));
            Box(cx + radius, y, 1, 2, Alpha(0xe4767dff, alpha));
        }
        Star(cx - 3, cy - 4, 3, Alpha(0xfff3dfff, alpha));
    }

    private ButtonLabel Caption(UiSnapshot layout, uint row)
    {
        var button = layout.Rows[(int)layout.Rows[(int)row].Parent];
        string text = layout.Origins[(int)row].Text;
        var runs = Glyphs(text, 18, 700);
        int left = runs.Min(q => q.X), top = runs[0].Y;
        int width = runs.Max(q => q.X + q.Width) - left, height = runs[^1].Y - top + 1;
        var coverage = new byte[width * height];
        foreach (var q in runs)
            coverage.AsSpan((q.Y - top) * width + q.X - left, q.Width).Fill((byte)q.Rgba);
        return new ButtonLabel(row, text, (int)(button.Transform.M02 + button.Bounds.Width / 2) + 14 + left,
            (int)(button.Transform.M12 + button.Bounds.Height / 2) + top, width, height,
            button.Enabled ? Cream : Muted, coverage, 0, 0);
    }

    private void DrawCaption(int index)
    {
        var label = Labels[index];
        int first = draw.Count;
        for (int y = 0; y < label.Height; ++y)
        {
            int x = 0, offset = y * label.Width;
            while (x < label.Width)
            {
                int start = x;
                byte alpha = label.Coverage[offset + x++];
                while (x < label.Width && label.Coverage[offset + x] == alpha) ++x;
                if (alpha != 0)
                    draw.Add(new PaintQuad(0, 0, label.X + start, label.Y + y,
                        x - start, 1, (label.Rgba & 0xffffff00) | alpha, label.Row));
            }
        }
        Labels[index] = label with { FirstQuad = first, QuadCount = draw.Count - first };
    }

    // Consume the existing simulation exactly once. Fully clipped particles
    // still have an entry, including those covered by the label's safety margin.
    private ParticleDraw Spark(Paint paint, ParticleDraw trace)
    {
        UiRow row = paint.Layout.Rows[(int)trace.Row];
        uint parent = paint.Layout.Rows[(int)row.Parent].Parent;
        var snapshot = paint.Layout.Rows[(int)parent].LocalId switch
        {
            16 => paint.Left,
            17 => paint.Right,
            _ => throw new InvalidOperationException("Effect slot without a card")
        };
        var p = snapshot.Particles.Span[trace.Particle];
        var t = row.Transform;
        var clip = row.Clip;
        int cx = (int)Math.Floor(t.M02 + (double)p.X * t.M00);
        int cy = (int)Math.Floor(t.M12 + (double)p.Y * t.M11);
        // The engine evolves both extents and opacity over the emitter's lifetime.
        int radius = (int)Math.Ceiling(Math.Min(p.Width * t.M00, p.Height * t.M11) * .5);
        int first = draw.Count;
        if (radius > 0 && (p.Rgba & 255) != 0)
        {
            for (int dy = -radius; dy <= radius; ++dy)
            for (int dx = -radius; dx <= radius; ++dx)
            {
                int d = Math.Max(Math.Abs(dx), Math.Abs(dy));
                if (dx != 0 && dy != 0 && (d > 1 || radius < 2)) continue;
                int x = cx + dx, y = cy + dy;
                if (x + .5 < clip.X || y + .5 < clip.Y ||
                    x + .5 >= clip.X + clip.Width || y + .5 >= clip.Y + clip.Height) continue;
                if (Protected(x, y)) continue;
                uint rgb = d == 0 ? 0xfffff000u : d == 1 ? 0xffe28a00u : 0xffb63200u;
                draw.Add(new PaintQuad(0, 0, x, y, 1, 1, rgb | (p.Rgba & 255), trace.Row));
            }
        }
        return trace with { FirstQuad = first, QuadCount = draw.Count - first };
    }

    private void Buttons(Paint paint)
    {
        var rows = paint.Layout.Rows;
        Labels = paint.Frame.Glyphs.Select(g => Caption(paint.Layout, g.Row)).ToArray();
        int caption = 0;
        foreach (var quad in paint.Quads)
        {
            var row = rows[(int)quad.Row];
            // Glyphs and quads follow the same layout order. Finish each button
            // before the next opaque face can cover its caption.
            if (row.Kind == UiKind.Button)
                while (caption < Labels.Length && Labels[caption].Row < quad.Row)
                    DrawCaption(caption++);
            if (row.Kind is UiKind.Text or UiKind.EffectSlot) continue;
            if (row.Kind == UiKind.Image)
            {
                var button = rows[(int)row.Parent];
                Crystal(quad, (int)(button.Transform.M02 + button.Bounds.Width / 2) - 20,
                        (int)(button.Transform.M12 + button.Bounds.Height / 2));
            }
            else draw.Add(quad);
        }
        Stars = paint.Frame.Particles.Select(trace => Spark(paint, trace)).ToArray();
        while (caption < Labels.Length) DrawCaption(caption++);
    }

    private void Hint(int x, string key, string title, uint selected = 0)
    {
        bool active = selected != 0;
        Facet(x, 480, 38, 30, 4, active ? selected : 0x526180ff);
        if (!active) Facet(x + 1, 481, 36, 28, 4, 0x182640ff);
        Label(key, x + 19, 495, 15, active ? 0x291f35ff : Cream, 700);
        Label(title, x + 66, 495, 16, active ? selected : 0xcedaeeff);
    }

    internal PaintQuad[] Compose(Paint paint, Shop shop, int mode, ulong hover, ulong pressed, string feedback)
    {
        draw.Clear();
        draw.AddRange(landscape);
        Reward(paint, shop.Left, false, hover, pressed);
        Reward(paint, shop.Right, true, hover, pressed);
        Star(760, 50, 6, Gold);
        Label($"已领取   {shop.Grants} / 2", 829, 50, 17, Cream);

        string prompt = mode switch
        {
            1 => "领取已禁用，按 3 开启领取",
            2 => "当前模拟领取失败，点击任一卡片试试",
            _ => "点击宝石按钮，每张卡可领取一次"
        };
        uint ink = mode == 1 ? Muted : mode == 2 ? Coral : shop.Grants > 0 ? Mint : Cream;
        Label(feedback.Length == 0 ? prompt : feedback, 470, 425, 18, ink);
        Box(104, 456, 732, 1, 0x394361ff);
        Hint(120, "1", "禁用", mode == 1 ? Muted : 0);
        Hint(246, "2", "失败", mode == 2 ? Coral : 0);
        Hint(372, "3", "成功", mode == 3 ? Gold : 0);
        Box(497, 484, 1, 22, 0x4e5e7eff);
        Hint(566, "R", "重置");
        Hint(722, "F5", "重载");
        Buttons(paint);
        return draw.ToArray();
    }
}
#endif
