#nullable enable
using System;
using System.Linq;
using Desktop;
using Nova.Gameplay;
using Nova.Ui;

namespace Live;

internal sealed class Scenario : IDisposable
{
    private readonly Port game = new();
    private readonly Options source;
    private bool withhold, shell;

    internal Scenario(Options opt)
    {
        source = opt;
        Stage();
    }

    private void Stage() => game.Stage(Buttons.Read(source.Directory, source.ContentPin, source.BuildId));

    internal Batch Render(ref GameFrame frame, Step step, Edge[] edges)
    {
        // The window can exist before the first game layout. This plain host
        // background holds no game input targets or presentation version.
        shell = step.Op == "shell";
        if (shell)
        {
            if (step.Number != 1 || step.Reject || edges.Length != 0)
                throw new InvalidOperationException("invalid boot frame");
            frame.Draw(1, 0, 0, frame.Width, frame.Height, 0x171732ff);
            return new(new { shell, game.PresentedVersion, game.Active });
        }
        withhold = step.Op == "withhold";
        switch (step.Op)
        {
            case "withhold" when game.Active == null: break; // Retry the same initial bindings.
            case "withhold": case "reload": Stage(); break;
            case "custom": game.Skin = PortSkin.Custom; break;
            case "default": game.Skin = PortSkin.Default; break;
            case "overlap": game.Overlap = step.Value == 1; break;
            case "alternate": game.AlternateTitle = step.Value == 1; break;
            case "wrong": game.WrongOrder = step.Value == 1; break;
            case "cancel": game.CancelCaptures(); break;
            case "disable": game.FlightEnabled = false; break;
            case "enable": game.FlightEnabled = true; break;
            case "": break;
            default: throw new InvalidOperationException(step.Op);
        }
        game.Update(ref frame);
        return new(new
        {
            game.Chinese, game.Launched, game.Height, game.Time, game.Plume, game.Clicked, game.Holding,
            skin = game.Skin.ToString(), game.Overlap, game.AlternateTitle, game.WrongOrder, game.FlightEnabled,
            game.InstanceId, game.InputVersion, game.CandidateVersion, game.PresentedVersion, game.Drawn, game.Active,
            routes = game.Routes.Select(r => new { r.Result.Gesture, r.Result.Action, r.Result.Activated }).ToArray()
        });
    }

    internal object After(Receipt receipt, ReadOnlySpan<uint> rows)
    {
        // A hidden swapchain receipt alone cannot authorize a new clickable layout.
        if (shell) return new { shell, game.PresentedVersion, game.PresentedSubmission, game.Active };
        bool displayed = receipt.Presented == 1 && !withhold;
        UiStatus result = game.Present(game.Candidate, receipt.Completion, displayed);
        if (displayed != (result == UiStatus.Ok)) throw new InvalidOperationException(result.ToString());
        return new { status = result.ToString(), withhold, game.PresentedVersion, game.PresentedSubmission,
                     game.Active, game.ActiveRevision, game.Holding };
    }

    public void Dispose() => game.Stop();
}
