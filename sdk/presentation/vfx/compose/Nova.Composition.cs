#nullable enable

using System;
using System.Buffers;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using Nova.Effects;
using Nova.Ui;

namespace Nova.Composition;

// Unit texels only. (0,0) is the host's solid white brush.
// Row indexes the exact layout and its source path, including for repeated slots.
[StructLayout(LayoutKind.Sequential)]
public readonly record struct PaintQuad(ulong Guid, ulong Slice, int X, int Y, int Width, int Height,
                                        uint Rgba, uint Row);

public sealed record ImageSlot(ulong Payload, ulong Guid, ulong Slice);
public sealed record EffectSlot(ulong Payload, EffectPlan Plan, EffectSnapshot Snapshot);
public sealed record GlyphMask(uint Row, int X, int Y, int Width, int Height, byte[] Coverage)
{
    /// <summary>Full paragraph metrics, including lines cut by the text box or parent clip.</summary>
    public IReadOnlyList<GlyphLine> Lines { get; init; } = [];
}

// A particle can contribute no pixels. Keep that fact separate from the live count.
public readonly record struct ParticleDraw(uint Row, ulong Generation, ulong Tick, ulong Emitter,
                                           int Particle, int FirstQuad, int QuadCount);

public sealed class PaintFrame
{
    private readonly PaintQuad[] quads;
    public UiSnapshot Layout { get; }
    public IReadOnlyList<GlyphMask> Glyphs { get; }
    public IReadOnlyList<ParticleDraw> Particles { get; }

    /// <summary>Independent submission buffer. Editing a copy never alters a later redraw.</summary>
    public PaintQuad[] Quads => (PaintQuad[])quads.Clone();
    public ReadOnlySpan<PaintQuad> Commands => quads;

    internal PaintFrame(UiSnapshot layout, PaintQuad[] commands, List<GlyphMask> masks, List<ParticleDraw> particles)
    {
        Layout = layout;
        quads = commands;
        Glyphs = masks.AsReadOnly();
        Particles = particles.AsReadOnly();
    }

    /// <summary>Report the actual presentation once. Diagnostic replays do not publish a new layout.</summary>
    public UiStatus Present(UiSession session, ulong submission, bool presented) =>
        session.Present(Layout, submission, presented);
}

/// <summary>
/// Compose the viewport's ordered UI and effect snapshots. No simulation, GPU access or input dispatch.
/// This path supports axis-aligned unit texels, straight alpha and shaped text paragraphs.
/// </summary>
public static class Composer
{
    private readonly record struct Box(int Left, int Top, int Right, int Bottom)
    {
        public int Width => Right - Left;
        public int Height => Bottom - Top;
        public Box Intersect(Box b) => new(Math.Max(Left, b.Left), Math.Max(Top, b.Top),
                                           Math.Min(Right, b.Right), Math.Min(Bottom, b.Bottom));
    }

    // Test pixel centres against half-open edges. Clamp before narrowing large offscreen positions.
    private static int Edge(double value)
    {
        if (!double.IsFinite(value)) throw new ArgumentException("Non-finite paint edge.");
        return (int)Math.Clamp(Math.Ceiling(value - 0.5), int.MinValue / 2, int.MaxValue / 2);
    }

    private static Box Pixels(UiTransform m, double x, double y, double width, double height) =>
        new(Edge(m.M02 + x * m.M00), Edge(m.M12 + y * m.M11),
            Edge(m.M02 + (x + width) * m.M00), Edge(m.M12 + (y + height) * m.M11));

    private static Box Clip(UiRect clip, Box viewport) =>
        new Box(Edge(clip.X), Edge(clip.Y), Edge(clip.X + clip.Width), Edge(clip.Y + clip.Height)).Intersect(viewport);

    private static uint Channel(uint a, uint b) => ((a & 255) * (b & 255) + 127) / 255;

    private static uint Modulate(uint tint, uint rgba) =>
        Channel(tint >> 24, rgba >> 24) << 24 | Channel(tint >> 16, rgba >> 16) << 16 |
        Channel(tint >> 8, rgba >> 8) << 8 | Channel(tint, rgba);

    private static uint Alpha(uint color, float opacity) =>
        (color & 0xffffff00u) | (uint)Math.Floor((color & 255) * (double)opacity + 0.5);

    // Each Build owns its rental, even on a nested or concurrent call. Only the
    // populated prefix is copied into the published frame. PaintQuad has no references.
    private sealed class CommandBuffer : IDisposable
    {
        private PaintQuad[] items = [];
        public int Count { get; private set; }

        public void Add(PaintQuad quad)
        {
            if (Count == items.Length)
            {
                var larger = ArrayPool<PaintQuad>.Shared.Rent(Count == 0 ? 1 : checked(Count * 2));
                if (Count != 0)
                {
                    items.CopyTo(larger, 0);
                    ArrayPool<PaintQuad>.Shared.Return(items);
                }
                items = larger;
            }
            items[Count++] = quad;
        }

        public PaintQuad[] Snapshot() => items.AsSpan(0, Count).ToArray();

        public void Dispose()
        {
            if (items.Length != 0) ArrayPool<PaintQuad>.Shared.Return(items);
            items = [];
            Count = 0;
        }
    }

    private static void Draw(CommandBuffer output, uint row, ulong guid, ulong slice, Box bounds, uint color)
    {
        if (bounds.Width <= 0 || bounds.Height <= 0 || (color & 255) == 0) return;
        output.Add(new PaintQuad(guid, slice, bounds.Left, bounds.Top, bounds.Width, bounds.Height, color, row));
    }

    private static void DrawText(CommandBuffer output, GlyphMask glyph, Box clip, uint color)
    {
        for (int y = 0; y < glyph.Height; ++y)
        {
            int offset = y * glyph.Width;
            int x = 0;
            while (x < glyph.Width)
            {
                int start = x;
                byte coverage = glyph.Coverage[offset + x++];
                while (x < glyph.Width && glyph.Coverage[offset + x] == coverage) ++x;
                if (coverage == 0) continue;
                uint rgba = (color & 0xffffff00u) | Channel(color, coverage);
                var run = new Box(glyph.X + start, glyph.Y + y, glyph.X + x, glyph.Y + y + 1);
                Draw(output, glyph.Row, 0, 0, run.Intersect(clip), rgba);
            }
        }
    }

    private static void DrawEffect(CommandBuffer output, List<ParticleDraw> source, uint index,
                                   UiRow row, EffectSlot effect, Box clip, uint color)
    {
        EffectSnapshot snapshot = effect.Snapshot;
        EffectReport report = snapshot.Report;
        var emitters = new Dictionary<ulong, EffectEmitter>();
        foreach (var emitter in effect.Plan.Emitters)
            emitters.Add(emitter.LocalId, emitter);

        var particles = snapshot.Particles.Span;
        if (report.Generation == 0 || report.Tick == 0 || report.Live != particles.Length ||
            emitters.Count != snapshot.States.Length || emitters.Count == 0)
            throw new ArgumentException($"Invalid effect snapshot at row {index}.");

        // States are in execution order, which may differ from declaration order.
        int particle = 0;
        foreach (var state in snapshot.States.Span)
        {
            if (!emitters.Remove(state.LocalId, out var emitter) || state.Live > emitter.Capacity ||
                state.Live > particles.Length - particle || state.Accepted > state.Live ||
                state.Requested != (ulong)state.Accepted + state.Dropped ||
                (state.Requested != 0 && state.Requested != emitter.Count))
                throw new ArgumentException($"Inconsistent emitter at row {index}.");

            for (uint j = 0; j < state.Live; ++j, ++particle)
            {
                EffectParticle p = particles[particle];
                if (p.LocalId != state.LocalId || p.Width < 0 || p.Height < 0)
                    throw new ArgumentException($"Invalid particle at row {index}.");

                Box bounds = Pixels(row.Transform, p.X - 0.5 * p.Width, p.Y - 0.5 * p.Height, p.Width, p.Height);
                int first = output.Count;
                Draw(output, index, emitter.TextureGuid, emitter.TextureLocalId, bounds.Intersect(clip),
                     Modulate(color, p.Rgba));
                source.Add(new ParticleDraw(index, report.Generation, report.Tick, p.LocalId,
                                            particle, first, output.Count - first));
            }
        }
        if (particle != particles.Length) throw new ArgumentException($"Unbound particles at row {index}.");
    }

    private static GlyphRequest TextRequest(UiSnapshot layout, int index, out Box bounds)
    {
        UiRow row = layout.Rows[index];
        UiOrigin origin = layout.Origins[index];
        string family = origin.InstanceFamily ?? origin.LocalFamily ?? layout.ThemeFamily ?? "Segoe UI";
        bounds = Pixels(row.Transform, row.Padding, row.Padding,
                        row.Bounds.Width - 2 * row.Padding, row.Bounds.Height - 2 * row.Padding);
        if (bounds.Width <= 0 || bounds.Height <= 0 || row.Lines == 0)
            throw new NotSupportedException($"Expected measured text in a nonempty text box at row {index}.");

        return new GlyphRequest(origin.Text, family, layout.Language, row.FontSize * row.Transform.M00,
                                row.Weight, bounds.Width, bounds.Height);
    }

    private static IReadOnlyList<GlyphLine> TextLines(UiRow row, UiOrigin origin, GlyphRaster.Metrics metrics,
                                                       GlyphRaster.Line[] lines, ref int cursor)
    {
        if (origin.MeasureWidth != 0 && (metrics.Width != row.TextWidth || metrics.Height != row.TextHeight ||
            metrics.Baseline != row.Baseline || metrics.Fallbacks != row.Fallbacks))
            throw new ArgumentException($"Text layout changed while painting {origin.File} {origin.Path}.");

        var result = new GlyphLine[row.Lines];
        if (lines.Length == 0)
        {
            // A batch of single lines still works with the original v1 library.
            result[0] = new(0, origin.Text.Length, 0, 0, metrics.Height, metrics.Baseline);
        }
        else
        {
            int start = 0;
            float top = 0;
            for (int i = 0; i < result.Length; ++i)
            {
                var line = lines[cursor++];
                result[i] = new(start, (int)line.Length, (int)line.NewlineLength, top, line.Height, line.Baseline);
                start += (int)line.Length;
                top += line.Height;
            }
        }
        return Array.AsReadOnly(result);
    }

    /// <summary>
    /// The host binds each nonzero payload to a unit-texel image or the current snapshot of its effect plan.
    /// Only the layout service can accept this frame's eventual presentation receipt.
    /// </summary>
    public static PaintFrame Build(UiSnapshot layout, int width, int height, ImageSlot[] images, EffectSlot[] effects)
    {
        ArgumentNullException.ThrowIfNull(layout);
        ArgumentNullException.ThrowIfNull(images);
        ArgumentNullException.ThrowIfNull(effects);
        if (width <= 0 || height <= 0 || layout.Rows.Count != layout.Origins.Count)
            throw new ArgumentException("Invalid composition target or missing origins.");

        var textures = new Dictionary<ulong, ImageSlot>();
        foreach (var image in images)
            if (image.Payload == 0 || image.Guid == 0 || !textures.TryAdd(image.Payload, image))
                throw new ArgumentException("Missing or duplicate image payload.");
        var bursts = new Dictionary<ulong, EffectSlot>();
        foreach (var effect in effects)
            if (effect.Payload == 0 || !bursts.TryAdd(effect.Payload, effect))
                throw new ArgumentException("Missing or duplicate effect payload.");

        // Flattened leaf opacity is already in the row.
        var requests = new List<GlyphRequest>();
        var boxes = new List<Box>();
        var layouts = new List<GlyphRaster.Layout>();
        bool multiline = false;
        for (int i = 0; i < layout.Rows.Count; ++i)
        {
            UiRow row = layout.Rows[i];
            UiTransform m = row.Transform;
            if (row.LocalId != layout.Origins[i].LocalId || (row.Parent != uint.MaxValue && row.Parent >= i))
                throw new ArgumentException($"Invalid layout origin at row {i}.");
            if (row.Blend != UiBlend.Alpha || m.M01 != 0 || m.M10 != 0 || m.M00 != m.M11 ||
                !float.IsFinite(m.M00) || m.M00 <= 0 || !float.IsFinite(row.Opacity) ||
                row.Opacity < 0 || row.Opacity > 1)
                throw new NotSupportedException($"Unsupported blend, transform or opacity at row {i}.");
            if (row.Parent != uint.MaxValue && layout.Rows[(int)row.Parent].Opacity != 1)
                throw new NotSupportedException($"Group opacity requires a separate compositing pass at row {row.Parent}.");
            if (row.Kind == UiKind.Text && layout.Origins[i].Text.Length != 0)
            {
                requests.Add(TextRequest(layout, i, out var box));
                boxes.Add(box);
                var origin = layout.Origins[i];
                multiline |= row.Lines > 1;
                layouts.Add(new(origin.MeasureWidth == 0 && row.Lines == 1 ? box.Width : origin.MeasureWidth,
                                origin.Wrap ? 1u : 0u, row.Lines));
            }
            else if (layout.Origins[i].Text.Length != 0)
                throw new NotSupportedException($"Use an explicit text row for the label at row {i}.");
        }

        byte[][] coverage = GlyphRaster.Render(requests.ToArray(), multiline ? layouts.ToArray() : null,
                                                out var metrics, out var lines);
        int cursor = 0;
        var viewport = new Box(0, 0, width, height);
        using var output = new CommandBuffer();
        var glyphs = new List<GlyphMask>();
        var particles = new List<ParticleDraw>();
        for (int i = 0; i < layout.Rows.Count; ++i)
        {
            UiRow row = layout.Rows[i];
            uint index = (uint)i;
            Box clip = Clip(row.Clip, viewport);
            Box bounds = Pixels(row.Transform, 0, 0, row.Bounds.Width, row.Bounds.Height);
            uint color = Alpha(row.Color, row.Opacity);
            switch (row.Kind)
            {
                case UiKind.Panel:
                case UiKind.Layer:
                    break;
                case UiKind.Button:
                    Draw(output, index, 0, 0, bounds.Intersect(clip), color);
                    break;
                case UiKind.Image:
                    if (!textures.TryGetValue(row.Payload, out var image))
                        throw new ArgumentException($"Unbound image at row {i}.");
                    Draw(output, index, image.Guid, image.Slice, bounds.Intersect(clip), color);
                    break;
                case UiKind.EffectSlot:
                    if (!bursts.TryGetValue(row.Payload, out var effect))
                        throw new ArgumentException($"Unbound effect at row {i}.");
                    DrawEffect(output, particles, index, row, effect, clip, color);
                    break;
                case UiKind.Text:
                    if (layout.Origins[i].Text.Length == 0) break;
                    Box box = boxes[glyphs.Count];
                    var mask = new GlyphMask(index, box.Left, box.Top, box.Width, box.Height, coverage[glyphs.Count])
                    {
                        Lines = TextLines(row, layout.Origins[i], metrics[glyphs.Count], lines, ref cursor)
                    };
                    glyphs.Add(mask);
                    DrawText(output, mask, clip, color);
                    break;
                default:
                    throw new NotSupportedException($"Unsupported control at row {i}.");
            }
        }
        return new PaintFrame(layout, output.Snapshot(), glyphs, particles);
    }
}
