#nullable enable
using System;
using System.IO;
using Nova.Gameplay;
using Nova.Play;
using Nova.Ui;

namespace Live;

internal sealed class Scenario(Options opt) : IDisposable
{
    private readonly TextCase game = new(File.ReadAllBytes(opt.Types!), opt.Width, opt.Height);
    private int width = 100, height = 128;

    internal Batch Render(ref GameFrame frame, Step step, Edge[] edges)
    {
        string? input = null;
        foreach (var e in edges)
        {
            var action = e.Kind == EdgeKind.Capture ? UiEvent.Press(1, e.X, e.Y) : UiEvent.Release(1, e.X, e.Y);
            input = game.Session.Process(action)[0].Status.ToString();
        }
        switch (step.Op)
        {
            case "width": width = step.Value; break;
            case "height": height = step.Value; break;
            case "": break;
            default: throw new InvalidOperationException(step.Op);
        }
        var paint = game.Prepare((ulong)step.Number, width, height: height, stableAction: true);
        var mask = paint.Glyphs[0];
        var payload = new uint[paint.Commands.Length * 10];
        int at = 0, coverage = 0;
        foreach (var quad in paint.Commands)
        {
            if (quad.Guid != 0 || quad.Slice != 0) throw new InvalidDataException("expected solid runs");
            if (quad.Row == mask.Row) coverage += quad.Width * quad.Height;
            payload[at] = BitConverter.SingleToUInt32Bits(quad.Width);
            payload[at + 2] = BitConverter.SingleToUInt32Bits(quad.X);
            payload[at + 4] = BitConverter.SingleToUInt32Bits(quad.Height);
            payload[at + 5] = BitConverter.SingleToUInt32Bits(quad.Y);
            payload[at + 6] = quad.Rgba;
            payload[at + 7] = quad.Row;
            payload[at + 9] = 1;
            at += 10;
        }
        return new(new { width, height, input, coverage, lines = mask.Lines.Count, mask.Row,
                         game.Clicks, game.LastActionTick, focused = game.Session.Focused }, payload);
    }

    internal object After(Receipt receipt, ReadOnlySpan<uint> rows) =>
        new { status = game.Present(receipt.Completion, receipt.Presented == 1).ToString() };

    public void Dispose() => game.Dispose();
}
