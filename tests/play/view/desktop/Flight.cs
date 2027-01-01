#nullable enable
using System;
using System.IO;
using Nova.Gameplay;

namespace Live;

internal sealed class Scenario : IDisposable
{
    private readonly FlightLoop game;
    private readonly BadgeFeedback effect = new();
    private FlightLoop.Stamp? original;
    private Action<uint>? callback;
    private ulong substep, fixture;
    private BadgeReceipt? response;
    private readonly string delayedImage;

    internal Scenario(Options opt)
    {
        delayedImage = Path.Combine(AppContext.BaseDirectory, "late.png");
        game = new FlightLoop(opt.Directory, opt.ContentPin, opt.BuildId);
        // S3 only exercises the presentation of a fixed positive receipt.
        // A victory is not a durable credit. No account or ledger is written.
        game.Outcome = won =>
        {
            if (won) response = effect.Receive(effect.Generation, ++fixture, true);
        };
        game.Overlay = Paint;
    }

    private void Paint(ref GameFrame frame)
    {
        if (game.ScreenName == "Won")
        {
            effect.Advance(++substep, checked((uint)(frame.ElapsedNs / 1000)));
            effect.Overlay(ref frame);
        }
        else if (effect.Last.Live != 0)
        {
            effect.Reopen();
        }
    }

    internal Batch Render(ref GameFrame frame, Step step, Edge[] edges)
    {
        if (step.Reject) throw new InvalidOperationException("flight requires presentation");
        response = null;
        switch (step.Op)
        {
            case "hold": game.HoldNext = true; break;
            case "missing": case "verify": case "awake": game.FaultNext = step.Op; break;
            case "cancel": game.Cancel(game.LastId); break;
            case "complete": game.Complete(step.Value == 0 ? game.LastId : checked((ulong)step.Value)); break;
            case "stale":
                callback!(42);
                if (game.DeliverImage(original!.Value,
                    File.ReadAllBytes(delayedImage)))
                    throw new InvalidOperationException("old PNG accepted");
                break;
            case "duplicate": response = effect.Receive(effect.Generation, fixture, true); break;
            case "redraw": return new(game.Redraw(ref frame));
            case "": break;
            default: throw new InvalidOperationException(step.Op);
        }
        return new(game.Step(ref frame));
    }

    internal object After(Receipt receipt, ReadOnlySpan<uint> rows)
    {
        game.FrameAccepted();
        if (original == null)
        {
            original = game.Accepted;
            callback = game.Subscribe(original!.Value);
        }
        return new { accepted = game.Accepted, fixture, response = response?.ToString(), effect.Last, effect.LastDraw };
    }

    public void Dispose()
    {
        try { game.Dispose(); }
        finally { effect.Dispose(); }
    }
}
