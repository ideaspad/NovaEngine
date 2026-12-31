#if !NOVA_PACK_ONLY
using System;
using System.Collections.Generic;
using System.IO;
using Nova.Composition;

// A second camera over the already painted frame. Both regions share a single
// submission and readback. Neither the scene nor the input session is consulted.
internal sealed class SecondView
{
    private readonly record struct Region(int X, int Y, int Width, int Height);
    private const int Scale = 2, Limit = 65536;
    private const uint Background = 0x000000ff;
    private static readonly Region Source = new(636, 212, 128, 112);
    private static readonly Region Target = new(8, 8, Source.Width * Scale, Source.Height * Scale);

    private readonly int[] rows;
    internal PaintQuad[] Quads { get; }

    private SecondView(PaintQuad[] quads, int[] rows)
    {
        Quads = quads;
        this.rows = rows;
    }

    internal static SecondView Compose(ReadOnlySpan<PaintQuad> commands)
    {
        if (commands.IsEmpty || commands.Length >= Limit)
            throw new InvalidDataException("Invalid primary view size.");

        var rows = new List<int>();
        var projected = new List<PaintQuad>();
        for (int i = 0; i < commands.Length; ++i)
        {
            var q = commands[i];
            // Both brushes are single texels. Cropping their geometry leaves
            // the sampled colour unchanged, including glyph coverage.
            if ((q.Guid, q.Slice) is not ((0, 0) or (0xc300000000000012UL, 7)) ||
                q.Width <= 0 || q.Height <= 0 || q.X < 0 || q.Y < 0 ||
                q.X > Display.Width - q.Width || q.Y > Display.Height - q.Height)
                throw new InvalidDataException($"Invalid source quad {i}.");

            int x = Math.Max(Source.X, q.X), y = Math.Max(Source.Y, q.Y);
            int right = Math.Min(Source.X + Source.Width, q.X + q.Width);
            int bottom = Math.Min(Source.Y + Source.Height, q.Y + q.Height);
            if (x >= right || y >= bottom) continue;
            if (commands.Length + 1 + projected.Count >= Limit)
                throw new InvalidDataException("Combined views exceed the display capacity.");
            rows.Add(i);
            projected.Add(q with
            {
                X = Target.X + (x - Source.X) * Scale, Y = Target.Y + (y - Source.Y) * Scale,
                Width = (right - x) * Scale, Height = (bottom - y) * Scale
            });
        }

        if (projected.Count == 0) throw new InvalidDataException("The second view has no content.");
        var quads = new PaintQuad[commands.Length + 1 + projected.Count];
        commands.CopyTo(quads);
        quads[commands.Length] = new PaintQuad(0, 0, Target.X, Target.Y, Target.Width, Target.Height,
                                                Background, uint.MaxValue);
        projected.CopyTo(quads, commands.Length + 1);
        return new SecondView(quads, rows.ToArray());
    }

    // The indices refer to ordered primary commands, distinct from the UI row
    // retained in each quad. The backing brush has no corresponding source row.
    internal object Snapshot() => new
    {
        source = Source, target = Target, scale = Scale, background = Background,
        original = Quads.Length - 1 - rows.Length, projected = rows.Length, rows
    };
}
#endif
