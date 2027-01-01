#nullable enable
using System;
using System.Threading.Tasks;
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
    private readonly bool realtime;
    private Task<BadgeResult>? work;
    private const int FirstCount = 6, LastCount = 8;
    private readonly Task<BadgeAccount.PreparedClaim?>?[] preparations =
        new Task<BadgeAccount.PreparedClaim?>?[LastCount - FirstCount + 1];
    private Task cleanup = Task.CompletedTask;
    private uint operation;
    private BadgeResult result;
    private bool visible, showing, held, denied;
    private uint button;
    private const uint Claim = 1, Check = 2;

    internal BadgePanel(string saveRoot, Func<ulong>? sincePresentationNs = null, bool realtime = false)
    {
        this.realtime = realtime;
        account = new BadgeAccount(saveRoot);
        // Reconcile before the first input, even when the first scene is the hangar.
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
        RetirePreparation();
        CancelInput();
        visible = showing = denied = false;
        button = 0;
        operation = 0;
        result = result with { Credited = false };
        stars.Reset();
#if !NOVA_PACK_ONLY
        Decision = null;
#endif
    }

    // One crystal per crossing. Every winning route reaches its final count
    // minus two by wave six. Stagger the possible outcomes across pickups so
    // even a last-wave miss leaves the selected draft eight seconds to flush.
    internal void PrimeFlight(int gems, float elapsed)
    {
        // Crossings in the fixed course are at 2, 5, ... 20, 23 seconds.
        const float SeventhCrossing = 20f;
        if (elapsed < SeventhCrossing) Prime(gems + 2);
    }

    // No publication, badge decision or UI transition before the actual click.
    internal void Prime(int gems)
    {
        if (!realtime || showing || result.Status == "claimed" || gems is < FirstCount or > LastCount)
            return;
        int slot = gems - FirstCount;
        if (preparations[slot] != null) return;
        var store = account;
        preparations[slot] = Task.Run(() => store.PrepareClaim(gems));
    }

    private void RetirePreparation()
    {
        for (int slot = 0; slot < preparations.Length; ++slot)
        {
            var abandoned = preparations[slot];
            if (abandoned == null) continue;
            preparations[slot] = null;
            var discard = Task.Run(async () => (await abandoned.ConfigureAwait(false))?.Dispose());
            cleanup = cleanup.IsCompletedSuccessfully ? discard : Task.WhenAll(cleanup, discard);
        }
    }

    private void OpenVictory()
    {
        showing = true;
        if (!realtime)
        {
            result = account.ReadReceipt();
            return;
        }

        // The ledger can change during flight. An earlier victory may still
        // own a write. Observe it, then read again without playing its effects.
        var prior = work;
        var store = account;
        result = new("pending", "", -1, -1, false);
        operation = 0;
        work = Task.Run(async () =>
        {
            if (prior != null) await prior.ConfigureAwait(false);
            return store.ReadReceipt();
        });
    }

    private void Submit(uint action, int gems)
    {
        if (!realtime)
        {
            Resolve(action, action == Check ? account.ReadReceipt() : account.Claim(gems));
            return;
        }
        // Never pass a borrowed frame, UI state or effects to the worker.
        var store = account;
        operation = action;
        if (action == Check)
        {
            RetirePreparation();
            work = Task.Run(store.ReadReceipt);
            return;
        }
        // The actual count owns exactly one slot. Other private flushes must
        // neither delay this request nor supply files to it.
        var pending = preparations[gems - FirstCount];
        preparations[gems - FirstCount] = null;
        work = Task.Run(async () =>
        {
            using var draft = pending == null ? null : await pending.ConfigureAwait(false);
            return store.Claim(gems, draft);
        });
    }

    private void Resolve(uint action, BadgeResult answer)
    {
#if !NOVA_PACK_ONLY
        int before = result.Balance;
#endif
        result = answer;
        if (action != 0 || answer.Status == "claimed") RetirePreparation();
        denied = action != 0 && answer.Status == "rejected";
        if (answer.Credited) stars.Receive((ulong)answer.Requests);
#if !NOVA_PACK_ONLY
        // A failed write is inconclusive. A CHECK never issues a new credit.
        if (action == Claim && answer.Status is "claimed" or "rejected")
            Decision = new("badge", "claim", answer.Credited, answer.Status, answer.RequestId,
                           "balance", before, answer.Balance, false);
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
        if (!showing) OpenVictory();
        else result = result with { Credited = false };
        if (work is { IsCompleted: true })
        {
            Resolve(operation, work.GetAwaiter().GetResult());
            work = null;
            operation = 0;
        }

        // Only a previously presented button can own the gesture. Arm neither
        // the victory transition nor a press that survived a lost capture.
        if (visible && button != 0)
        {
            ui.Update(ref frame, [new UiButton(button, bounds)], view.S, view.X, view.Y);
            held = ui.Held(button);
            if (ui.Clicked(button))
            {
                Submit(button, gems);
                CancelInput();
            }
        }

        uint next = work != null ? 0 : result.Status switch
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
        // Keep the pressed face until the durable answer arrives. The
        // disabled button cannot capture another press while the store is busy.
        BadgeArtwork.Draw(ref frame, view, result.Status, held || operation != 0, denied);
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

    public void Dispose()
    {
        // Finish accepted work before the host releases the installation lock.
        RetirePreparation();
        try { Task.WhenAll(work ?? Task.CompletedTask, cleanup).GetAwaiter().GetResult(); }
        finally { stars.Dispose(); }
    }
}
