#nullable enable
using System;
using Desktop;
using Nova.Gameplay;
#if !NOVA_PACK_ONLY
using Nova.Application;
#endif

namespace Project;

// Called after the result HUD has drawn. Victory alone never submits a claim.
internal sealed class BadgePanel : IDisposable
{
    private readonly BadgeAccount account;
    private readonly BadgeStars stars;
    private readonly UiContext ui = new();
    private BadgeResult result;
    private bool visible, showing, held, denied;
    private uint button;
    private const uint Claim = 1, Check = 2;

    internal BadgePanel(string saveRoot, Func<ulong>? sincePresentationNs = null)
    {
        account = new BadgeAccount(saveRoot);
        result = account.ReadReceipt();
        stars = new(sincePresentationNs);
    }

#if !NOVA_PACK_ONLY
    private string Action => button == Check ? "check" : "claim";
    private ulong generation;
    private UiRect area;
    internal int Balance => result.Balance;
    internal Decision? Decision { get; private set; }
    internal Target[] Targets => visible && button != 0
        ? [new Target("badge", Action, area.X, area.Y, area.Width, area.Height, generation)]
        : [];
    internal object State => new
    {
        result.Status, result.RequestId, result.Balance, result.Requests, held, credit = result.Credited,
        effect = stars.State
    };
#endif

    internal void CancelInput()
    {
        held = false;
        ui.Reset();
    }

    internal void Reset()
    {
        CancelInput();
        visible = showing = denied = false;
        button = 0;
        result = result with { Credited = false };
        stars.Reset();
#if !NOVA_PACK_ONLY
        Decision = null;
#endif
    }

    internal void Update(ref GameFrame frame, bool won, int gems)
    {
#if !NOVA_PACK_ONLY
        Decision = null;
#endif
        if (!won) { Reset(); return; }
        Viewport view = new(frame.Width, frame.Height);
        var bounds = BadgeArtwork.Bounds;
        if (!showing)
        {
            result = account.ReadReceipt();
            showing = true;
        }
        else result = result with { Credited = false };

        // Only a previously presented button can own the gesture. Arm neither
        // the victory transition nor a press that survived a lost capture.
        if (visible && button != 0)
        {
            ui.Update(ref frame, [new UiButton(button, bounds)], view.S, view.X, view.Y);
            held = ui.Held(button);
            if (ui.Clicked(button))
            {
#if !NOVA_PACK_ONLY
                int before = result.Balance;
#endif
                result = button == Check ? account.ReadReceipt() : account.Claim(gems);
                denied = result.Status == "rejected";
                if (result.Credited) stars.Receive((ulong)result.Requests);
#if !NOVA_PACK_ONLY
                // An unresolved write is not proof of a rejection. CHECK
                // only reconciles past work and never claims a new credit.
                if (button == Claim && result.Status is "claimed" or "rejected")
                    Decision = new("badge", Action, result.Credited, result.Status, result.RequestId,
                                   "balance", before, result.Balance, false);
#endif
                CancelInput();
            }
        }

        uint next = result.Status switch
        {
            "pending" => Check,
            "claimed" => 0,
            _ when denied => 0,
            _ => Claim
        };
#if !NOVA_PACK_ONLY
        if (button != next) ++generation;
#endif
        button = next;
        BadgeArtwork.Draw(ref frame, view, result.Status, held, denied);
        stars.Draw(ref frame, view);
#if !NOVA_PACK_ONLY
        area = view.Rect(bounds.X, bounds.Y, bounds.Width, bounds.Height);
        if (Decision is { Accepted: true } && stars.Submitted > 0)
            Decision = Decision with { Feedback = true };
#endif
    }

    internal void Presented(ulong submission)
    {
        if (submission == 0) throw new ArgumentOutOfRangeException(nameof(submission));
        visible = showing;
        stars.Presented();
    }

    public void Dispose() => stars.Dispose();
}
