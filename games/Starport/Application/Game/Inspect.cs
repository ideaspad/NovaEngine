#nullable enable
#if !NOVA_PACK_ONLY
using System;
using System.Collections.Generic;
using System.Linq;
using Nova.Application;
using Nova.Ui;

namespace Project;

public sealed partial class Game
{
    private readonly string session = Guid.NewGuid().ToString("N");
    private readonly List<object> routes = new(2);
    private readonly List<Decision> decisions = new(2);
    private StartInfo? start;
    private string? lastFlightRequest, lastLanguageRequest;
    private ulong steps, elapsedNs, emitted, dropped, inputVersion, clicked, landings, lastLanding;

    public void Reload(Action? beforePublish = null)
    {
        ObjectDisposedException.ThrowIf(stopped, this);
        if (pending != null || start == null) throw new InvalidOperationException("Cannot reload during a frame.");
        var candidate = new Controls(start);
        beforePublish?.Invoke();
        staged = candidate;
    }

    public Observation Inspect()
    {
        ObjectDisposedException.ThrowIf(stopped, this);
        if (pending != null || controls == null || viewport.Shown is not UiDisplay display)
            throw new InvalidOperationException("A displayed frame is required.");

        // Take the hit geometry from the display, including its clip and binding.
        // Never infer the active target from a newer on-disk candidate.
        Target TargetFor(UiCommand command)
        {
            bool left = command.Owner.LocalId == Language;
            string name = left ? "language" : "flight";
            var r = command.Pixels;
            return new Target(name, name, r.X, r.Y, r.Width, r.Height, command.Owner.Generation,
                              left ? null : drawn.Source);
        }
        var targets = display.Commands.Where(row => row.Part.Slot == UiPaintSlot.Content).Select(TargetFor).ToArray();
        var state = new
        {
            chinese, launched, height, time, grounded = Grounded, language = display.Frame.Language,
            rocketX, rocketY, nozzle, scale, clicked, holding = viewport.Held(Language) ? Language :
                viewport.Held(Flight) ? Flight : 0,
            inputVersion, presentedVersion = display.Frame.Version, presentedSubmission = display.Submission,
            active = drawn, activeRevision = controls.Revision, revision = controls.Revision,
            plume = new { steps, elapsedNs, requested = emitted + dropped, emitted, dropped,
                          live = exhaust.Count, capacity = exhaust.Capacity },
            landings, lastLanding, lastFlightRequest, lastLanguageRequest,
            measures = new { chinese = chinese ? 1 : 0, launched = launched ? 1 : 0 },
            routes = routes.ToArray(), decisions = decisions.ToArray()
        };
        return new Observation(instance, load, state, targets, decisions.Count == 1 ? decisions[0] : null);
    }
}
#endif
