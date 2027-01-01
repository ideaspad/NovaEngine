#nullable enable
using System;
using System.IO;
using Nova.Gameplay;
using Nova.Play.View;
using Nova.Ui;

namespace Live;

internal sealed class Scenario(Options opt) : IDisposable
{
    private readonly ListCase game = new(File.ReadAllBytes(opt.Types!));
    private UiImageTicket image;
    private bool invalid;

    internal Batch Render(ref GameFrame frame, Step step, Edge[] edges)
    {
        invalid = false;
        game.Input(ref frame);
        string? result = null;
        switch (step.Op)
        {
            case "jump": game.Jump(step.Value); break;
            case "move": game.Move(step.Value); break;
            case "image": image = game.RequestImage(step.Value); break;
            case "late": result = game.ResolveImage(image, 77).ToString(); break;
            case "activate": result = game.Activate().Status.ToString(); break;
            case "duplicate" when step.Reject:
                // A duplicate exists only when the real last key and its
                // deliberately invalid spacer are in the same four slots.
                game.Jump(4093);
                game.DuplicateTail(true);
                break;
            case "": break;
            default: throw new InvalidOperationException(step.Op);
        }
        try { game.Draw(ref frame); }
        catch (UiException e) when (step.Op == "duplicate")
        {
            invalid = true;
            result = e.Status.ToString();
        }
        finally { game.DuplicateTail(false); }
        if (!invalid && step.Op == "duplicate") throw new InvalidOperationException("duplicate tail accepted");
        return new(new { result, game.Focused, game.Top, game.LastActivated, game.Activations });
    }

    internal object After(Receipt receipt, ReadOnlySpan<uint> rows)
    {
        var status = invalid ? "invalid" : game.Present(receipt.Completion, receipt.Presented == 1).ToString();
        return new { status, game.Top, game.First, game.Focused, game.LastActivated, game.Activations,
                     upper = game.Hit(216, 292), lower = game.Hit(216, 380) };
    }

    public void Dispose() => game.Dispose();
}
