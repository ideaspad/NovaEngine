#nullable enable
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.CompilerServices;
using System.Text.Json;
using System.Threading;
using Nova.Gameplay;
using Nova.Language;
using Project;

// The two latches are inserted only in the external test copy of BadgeAccount.
// No fake answers: every accepted result goes through the real disk and lock.
internal static partial class TestAsync
{
    private const uint Claim = 0xffd16bff, Owned = 0x83f7bbff, Check = 0xafdaffff, Denied = 0xff98abff;
    private static readonly ManualResetEventSlim entered = new(), resume = new(true);
    private static readonly List<object> samples = [];
    private static volatile string gate = "";
    private static ulong seq;
    private static int claims, reads, checks;
    private static long beginClaim, firstFlush, lastFlush, lastMove;
    private static double maxUpdate;
    private static string root = "";

    internal static void Observe(string step)
    {
        if (step == "claim")
        {
            Interlocked.Increment(ref claims);
            beginClaim = Stopwatch.GetTimestamp();
            firstFlush = lastFlush = lastMove = 0;
        }
        if (step == "flush") Interlocked.CompareExchange(ref firstFlush, Stopwatch.GetTimestamp(), 0);
        if (step == "flushed")
        {
            Interlocked.Exchange(ref lastFlush, Stopwatch.GetTimestamp());
            Interlocked.Increment(ref flushed);
        }
        if (step == "moved") lastMove = Stopwatch.GetTimestamp();
        if (step == "read") Interlocked.Increment(ref reads);
        if (step != gate) return;
        entered.Set();
        if (!resume.Wait(5000)) throw new TimeoutException("UI thread waited on storage");
    }

    private static void Arm(string step)
    {
        entered.Reset();
        resume.Reset();
        gate = step;
    }

    private static void Release()
    {
        gate = "";
        resume.Set();
    }

    private static void Require(bool ok, string reason)
    {
        if (!ok) throw new InvalidDataException(reason);
        ++checks;
    }

    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame Frame(Session session, ulong now, ulong dt,
                                          ReadOnlySpan<uint> input, Span<uint> rows);

    private readonly record struct Picture(uint Face, int Stars, uint Y);

    private static Picture Draw(BadgePanel panel, int gems, EdgeKind? edge = null)
    {
        uint[] input = [0x4e470002, 960, 540, 0, edge.HasValue ? 1u : 0u, 0, 0,
                        edge == EdgeKind.Capture ? 2u : 0u, 0, 256u + (uint)edge.GetValueOrDefault(), 1, 757, 366];
        uint[] rows = new uint[3 + 10 * GameFrame.MaxSprites];
        rows[0] = input[0];
        var frame = Frame(default, ++seq * 10_000_000, 10_000_000, input, rows);
        long begin = Stopwatch.GetTimestamp();
        panel.Update(ref frame, true, gems);
        panel.Presented(seq);
        maxUpdate = Math.Max(maxUpdate, Stopwatch.GetElapsedTime(begin).TotalMilliseconds);
        uint face = 0, y = 0;
        int stars = 0;
        for (int i = 3; i < 3 + 10 * frame.SpriteCount; i += 10)
        {
            if (rows[i + 7] == 3406) { face = rows[i + 6]; y = rows[i + 5]; }
            if (rows[i + 7] is >= 3500 and <= 3511) ++stars;
        }
        Require(face != 0, "missing badge");
        return new(face, stars, y);
    }

    private static Picture Await(BadgePanel panel, int gems, uint face, uint waiting = Check, uint? y = null)
    {
        var watch = Stopwatch.StartNew();
        while (watch.ElapsedMilliseconds < 5000)
        {
            var image = Draw(panel, gems);
            if (image.Face == face) return image;
            Require(image.Face == waiting && image.Stars == 0, "unexpected intermediate face or early burst");
            Require(y == null || image.Y == y, "pressed button released before final result");
            Thread.Sleep(2);
        }
        throw new TimeoutException($"missing {face:X}");
    }

    private static BadgePanel Open(string save, int gems = 8)
    {
        int before = reads;
        var panel = new BadgePanel(save, () => 10_000_000, realtime: true);
        Require(reads == before + 1 && File.Exists(Book(save)), "startup did not reconcile");
        Require(Await(panel, gems, Claim).Stars == 0, "incorrect first lookup");
        return panel;
    }

    private static string Book(string save) => Path.Combine(save, "badge", "ledger", "ledger.json");
    private static void Audit(string save, bool accepted = true)
    {
        var row = new BadgeAccount(save).ReadReceipt();
        Require(row.Requests == 1 && row.Balance == (accepted ? 1 : 0) && !row.Credited &&
                row.Status == (accepted ? "claimed" : "rejected") && row.RequestId.Length == 32,
                "wrong balance, request count or credit");
        Require(!Directory.EnumerateFiles(save, "*.tmp", SearchOption.AllDirectories).Any(), "unfinished write");
    }

    private static void Timing(int gems, bool accepted, int holdMs)
    {
        string save = Path.Combine(root, $"timing-{gems}-{holdMs}");
        using var panel = Open(save, gems);
        var original = File.ReadAllBytes(Book(save));
        int before = claims;
        var up = Draw(panel, gems);
        var down = Draw(panel, gems, EdgeKind.Capture);
        Require(down.Face == Claim && down.Y != up.Y, "missing press");
        if (holdMs != 0) Arm("flush");
        maxUpdate = 0;
        long release = Stopwatch.GetTimestamp();
        Require(Draw(panel, gems, EdgeKind.Uncapture) == down, "release lost pressed face");
        int frames = 0;
        if (holdMs != 0)
        {
            Require(entered.Wait(3000), "no real write");
            var blocked = Stopwatch.StartNew();
            do
            {
                panel.CancelInput();
                Require(Draw(panel, gems, frames % 2 == 0 ? EdgeKind.Capture : EdgeKind.Uncapture) == down,
                        "repeated click or focus loss changed busy feedback");
#if !NOVA_PACK_ONLY
                Require(panel.Decision == null && panel.Targets.Length == 0 && panel.Balance == 0, "early decision");
#endif
                ++frames;
                Thread.Sleep(3);
            } while (blocked.ElapsedMilliseconds < holdMs || frames < 4);
            Require(claims == before + 1 && original.AsSpan().SequenceEqual(File.ReadAllBytes(Book(save))),
                    "duplicate request or early ledger change");
            Release();
        }
        var initial = Await(panel, gems, accepted ? Owned : Denied, Claim, down.Y);
        double At(long stamp) => Stopwatch.GetElapsedTime(release, stamp).TotalMilliseconds;
        double ms = At(Stopwatch.GetTimestamp());
        double maxUiMs = maxUpdate;
        Require(initial.Stars == (accepted ? 12 : 0), "incorrect credit effect");
#if !NOVA_PACK_ONLY
        Require(panel.Decision is { Action: "claim", Before: 0 } d && d.Feedback == accepted &&
                d.Accepted == accepted && d.After == (accepted ? 1 : 0), "wrong decision");
#endif
        for (int i = 0; i < 55; ++i)
        {
            var image = Draw(panel, gems, i % 2 == 0 ? EdgeKind.Capture : EdgeKind.Uncapture);
            Require(image.Face == initial.Face && (i < 50 && accepted || image.Stars == 0), "repeat or late burst");
        }
        Require(claims == before + 1, "multiple claim invocations");
        Audit(save, accepted);
        var sample = new { gems, accepted, holdMs, blockedFrames = frames, maxUiMs, ms, within750 = ms <= 750,
                           startMs = At(beginClaim), firstFlushMs = At(firstFlush),
                           flushedMs = At(lastFlush), publishedMs = At(lastMove) };
        samples.Add(sample);
        Require(release <= beginClaim && beginClaim <= firstFlush && firstFlush <= lastFlush &&
                lastFlush <= lastMove && sample.publishedMs <= ms, "out-of-order publication or feedback");
        Require(maxUiMs < 750, "blocked update");
        // A deliberately over-budget device must never elicit a fabricated receipt.
        Require((ms <= 750) == (holdMs <= 750), "unexpected release-to-draw deadline " +
                JsonSerializer.Serialize(sample));
    }

    private static void Reopen()
    {
        string save = Path.Combine(root, "reopen");
        using var panel = new BadgePanel(save, realtime: true);
        Require(new BadgeAccount(save).Claim(8).Credited, "external credit");
        Arm("read");
        Require(Draw(panel, 8).Face == Check && entered.Wait(3000), "blocked victory read");
        for (int i = 0; i < 8; i++) Require(Draw(panel, 8).Face == Check, "stale result during refresh");
        Release();
        Require(Await(panel, 8, Owned).Stars == 0, "credit repeated after external change");
        Audit(save);
    }

    private static void Leave(bool close)
    {
        string save = Path.Combine(root, close ? "close" : "reset");
        using var panel = Open(save);
        Arm("flush");
        Draw(panel, 8, EdgeKind.Capture);
        Draw(panel, 8, EdgeKind.Uncapture);
        Require(entered.Wait(3000), "accepted work missing");
        if (close)
        {
            var unlock = new Thread(() => { Thread.Sleep(80); Release(); });
            unlock.Start();
            panel.Dispose();
            Require(resume.IsSet, "close abandoned pending write");
            unlock.Join();
        }
        else
        {
            panel.Reset();
            Require(Draw(panel, 8).Face == Check, "stale result on return");
            Release();
            Require(Await(panel, 8, Owned).Stars == 0, "old effect crossed scene boundary");
#if !NOVA_PACK_ONLY
            Require(panel.Decision == null, "old decision survived reset");
#endif
        }
        Audit(save);
    }

    private static void Recover()
    {
        string save = Path.Combine(root, "progress");
        using var panel = Open(save);
        int before = claims;
        using (File.Open(Path.Combine(save, "badge", "client", "progress.json"),
                         FileMode.Open, FileAccess.Read, FileShare.Read))
        {
            Draw(panel, 8, EdgeKind.Capture);
            Draw(panel, 8, EdgeKind.Uncapture);
            Require(Await(panel, 8, Check, Claim).Stars == 0, "premature feedback on write error");
        }
        Arm("read");
        Draw(panel, 8, EdgeKind.Capture);
        Draw(panel, 8, EdgeKind.Uncapture);
        Require(entered.Wait(3000) && Draw(panel, 8).Face == Check, "CHECK blocked the UI");
        Release();
        Require(Await(panel, 8, Owned).Stars == 0 && claims == before + 1, "CHECK sent another claim");
        Audit(save);
    }

    private static void Main(string[] args)
    {
        root = args[0];
        if (args.Length == 3 && args[2] == "prime")
        {
            PrimeCases(int.Parse(args[1]));
            return;
        }
        using (var sync = new BadgePanel(Path.Combine(root, "command"), () => 10_000_000))
        {
            Require(Draw(sync, 8).Face == Claim, "unexpected command lookup frame");
            Draw(sync, 8, EdgeKind.Capture);
            Require(Draw(sync, 8, EdgeKind.Uncapture) is { Face: Owned, Stars: 12 }, "late command feedback");
        }
        Timing(8, true, 0);
        foreach (int gems in new[] { 6, 7, 8 }) Timing(gems, gems >= int.Parse(args[1]), 150);
        Timing(8, true, 800);
        Reopen();
        Leave(false);
        Leave(true);
        Recover();
        Console.WriteLine(JsonSerializer.Serialize(new { checks, frames = seq, claims, reads, samples }));
    }
}
