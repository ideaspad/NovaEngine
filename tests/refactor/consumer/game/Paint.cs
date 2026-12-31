using System;
using System.Collections.Generic;
using System.Globalization;
using Nova.Composition;
using Nova.Effects;
using Nova.Ui;

// One immutable submission and its reverse index. Input routes come from
// UiSession; visual contributors come from these exact, already clipped quads.
internal sealed class Paint
{
    internal sealed record Binding(uint Row, string LocalId, string Button, ulong Instance, FloatSlot Address);

    internal PaintFrame Frame { get; }
    internal UiSnapshot Layout => Frame.Layout;
    internal EffectSnapshot Left { get; }
    internal EffectSnapshot Right { get; }
    internal PaintQuad[] Quads => (PaintQuad[])commands.Clone();

    private readonly PaintQuad[] commands;
    private readonly Binding[] bindings;

    internal Paint(PaintFrame frame, Binding[] bindings, EffectSnapshot left, EffectSnapshot right, bool occlude)
    {
        Frame = frame;
        this.bindings = bindings;
        Left = left;
        Right = right;
        // The diagnostic cover is an actual draw above the UI. It has no
        // associated layout row and doesn't modify the underlying hit test.
        commands = occlude
            ? [.. frame.Commands, new PaintQuad(0, 0, 676, 254, 8, 8, 0x405878ff, uint.MaxValue)]
            : frame.Quads;
    }

    private object Pick(int x, int y)
    {
        var contributors = new List<object>();
        double remaining = 1;
        int images = 0;
        FloatSlot? address = null;
        for (int i = commands.Length - 1; i >= 0; --i)
        {
            var q = commands[i];
            if (x < q.X || x >= q.X + q.Width || y < q.Y || y >= q.Y + q.Height)
                continue;
            // The solid brush and the selected one-texel blade are opaque.
            byte alpha = (byte)(q.Rgba & 255);
            double contribution = remaining * (alpha / 255.0);
            contributors.Add(new { quad = i, q.Row, alpha, contribution });
            foreach (Binding binding in bindings)
            {
                if (binding.Row != q.Row) continue;
                ++images;
                if (contribution > 0) address = binding.Address;
            }
            remaining *= (255 - alpha) / 255.0;
        }
        if (images != 1) address = null;
        return new { x, y, occluded = images == 1 && address == null, address, contributors };
    }

    internal object Snapshot(UiSnapshot shown, UiSession session)
    {
        object Hit(int x, int y)
        {
            var hit = session.HitTest(x, y);
            string? localId = hit.Row == uint.MaxValue ? null
                : shown.Origins[(int)hit.Row].LocalId.ToString(CultureInfo.InvariantCulture);
            return new { x, y, hit.Input, hit.Row, hit.Action, localId };
        }
        return new
        {
            shown.Version, shown.Submission, shown.Rows, shown.Origins,
            quads = Quads, Frame.Glyphs, Frame.Particles, bindings,
            pick = Pick(680, 258), hits = new[] { Hit(680, 258), Hit(224, 262), Hit(704, 262) }
        };
    }
}
