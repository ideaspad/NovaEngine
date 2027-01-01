#nullable enable
using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.CompilerServices;
using System.Text.Json;
using Desktop;
using Nova.Gameplay;
using Nova.Language;
using Project;

internal static class TestBadge
{
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    private static int checks;
    private static ulong seq;
    private static readonly List<object> frames = [];

    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame Frame(Session session, ulong time, ulong dt, ReadOnlySpan<uint> input, Span<uint> rows);

    private static void Require(bool condition, string check)
    {
        if (!condition) throw new InvalidDataException(check);
        ++checks;
    }

    private static int Count(uint[] rows, uint min, uint max)
    {
        int count = 0;
        for (int i = 0; i < rows[2]; i++)
        {
            uint tag = rows[10 + i * 10];
            if (tag >= min && tag <= max) ++count;
        }
        return count;
    }

    private static uint[] Draw(BadgePanel panel, Simulation sim, string input = "", ulong ms = 10,
                               int x = 757, int y = 366, bool shown = true)
    {
        uint[] words = new uint[9 + input.Length * 4];
        words[0] = 0x4e470002;
        words[1] = 960;
        words[2] = 540;
        words[4] = (uint)input.Length;
        for (int i = 0; i < input.Length; i++)
        {
            var down = input[i] == '+';
            words[9 + i * 4] = 256 + (uint)(down ? EdgeKind.Capture : EdgeKind.Uncapture);
            words[10 + i * 4] = 1;
            words[11 + i * 4] = unchecked((uint)x);
            words[12 + i * 4] = unchecked((uint)y);
            words[7] = down ? 2u : 0u;
        }
        uint[] rows = new uint[3 + 10 * GameFrame.MaxSprites];
        rows[0] = 0x4e470002;
        var frame = Frame(default, ++seq, ms * 1_000_000, words, rows);
        new Hud().Draw(ref frame, new Viewport(960, 540), sim.Won ? Screen.Won : Screen.Lost, sim);
        panel.Update(ref frame, sim.Won, sim.Gems);
        if (shown) panel.Presented(seq);
        Require((Count(rows, 3400, 3499) > 0) == sim.Won, "button visibility");
        Require(Count(rows, 3016, 3017) == Math.Max(0, sim.Gems - 6), "bonus stars changed");
        Require(rows[2] + 10 <= GameFrame.MaxSprites, "no room for navigation");
        frames.Add(new
        {
            seq, input, ms, x, y, shown, sim.Gems, sim.Won,
            stars = Count(rows, 3500, 3511),
#if !NOVA_PACK_ONLY
            panel.Balance, panel.State, panel.Decision, panel.Targets,
#endif
            rows = rows.AsSpan(3, (int)rows[2] * 10).ToArray()
        });
        return rows;
    }

    private static Simulation Run(string route, bool won, int gems)
    {
        var sim = new Simulation();
        sim.Reset();
        for (int i = 0; i < 2500; i++)
        {
            if (i % 300 == 0 && i < 2400) sim.Select(route[i / 300] == 'L' ? 0 : 1);
            sim.Step(.01f);
        }
        Require(sim.Won == won && sim.Gems == gems, $"simulation result {route} {sim.Gems}");
        return sim;
    }

    private static void Route(string root, string route, bool won, int gems)
    {
        var sim = Run(route, won, gems);
        using var panel = new BadgePanel(root);
        var audit = new BadgeAccount(root);
        Draw(panel, sim, "+-", shown: false);
        Draw(panel, sim, "+-");
        Draw(panel, sim, "+");
        panel.CancelInput();
        Draw(panel, sim, "-");
        Draw(panel, sim, "+");
        Draw(panel, sim, "-", x: 862);
        Draw(panel, sim, "+-", y: 402);
        Draw(panel, sim, "+-", x: 651);
        Draw(panel, sim, "+");
        panel.Reset();
        Draw(panel, sim);
        Draw(panel, sim, "-");
        Require(audit.ReadReceipt() == new BadgeResult("unclaimed", "", 0, 0, false), "early claim");
        Draw(panel, sim, "+");
        var release = Draw(panel, sim, "-", ms: gems == 7 ? 0u : 10u);
        var receipt = audit.ReadReceipt();
        if (!won)
        {
            Require(receipt.Requests == 0 && Count(release, 3500, 3511) == 0, "award on loss");
            return;
        }
        Require(receipt is { Status: "claimed", Requests: 1, Balance: 1, Credited: false }, "missing credit");
#if !NOVA_PACK_ONLY
        Require(panel.Decision is { Target: "badge", Action: "claim", Accepted: true, Measure: "balance",
                                    Before: 0, After: 1 } && panel.Decision.Request == receipt.RequestId,
                                    "inconsistent decision");
        Require(panel.Decision!.Feedback == (gems != 7), "feedback does not track draw");
#endif
        if (gems == 7)
        {
            Require(Count(release, 3500, 3511) == 0, "zero-step update advanced VFX");
            release = Draw(panel, sim);
        }
        Require(Count(release, 3500, 3511) == 12, "missing stars");
        var retry = Draw(panel, sim, "+-+-", ms: 125);
        Require(Count(retry, 3500, 3511) == 12, "duplicate grant or missing stars");
        for (int i = 0; i < 2; i++) Draw(panel, sim, ms: 125);
        Require(Count(Draw(panel, sim, ms: 125), 3500, 3511) == 0, "late stars");
        panel.Reset();
        Draw(panel, sim);
        var repeat = Draw(panel, sim, "+-");
        Require(Count(repeat, 3500, 3511) == 0 && audit.ReadReceipt() == receipt, "duplicate after reset");
        using var next = new BadgePanel(root);
        Draw(next, sim);
        repeat = Draw(next, sim, "+-");
        Require(Count(repeat, 3500, 3511) == 0 && audit.ReadReceipt() == receipt, "duplicate after reopen");
    }

    private static void Locked(string root)
    {
        var sim = Run("LRLRLRRL", true, 6);
        using var panel = new BadgePanel(root);
        Draw(panel, sim);
        using (File.Open(Path.Combine(root, "badge", ".writer"), FileMode.Open, FileAccess.ReadWrite, FileShare.None))
        {
            Require(Count(Draw(panel, sim, "+-"), 3500, 3511) == 0, "writer conflict fabricated credit");
#if !NOVA_PACK_ONLY
            Require(panel.Balance < 0 && panel.Decision == null, "unknown reported as a final decision");
#endif
        }
        var audit = new BadgeAccount(root);
        var afterCheck = Draw(panel, sim, "+-");
        Require(Count(afterCheck, 3500, 3511) == 0 && audit.ReadReceipt().Requests == 0, "CHECK should not send");
        Require(Count(Draw(panel, sim, "+-"), 3500, 3511) == 12 && audit.ReadReceipt().Requests == 1,
                "explicit claim after unlock failed");
    }

    private static void DuplicateReceipt()
    {
        using var stars = new BadgeStars();
        uint[] words = [0x4e470002, 960, 540, 0, 0, 0, 0, 0, 0];
        uint[] rows = new uint[3 + 10 * GameFrame.MaxSprites];
        var frame = Frame(default, 0, 125_000_000, words, rows);
        Viewport view = new(960, 540);
        for (int i = 0; i < 6; i++)
        {
            if (i == 5) stars.Reset();
            rows[2] = 0;
            stars.Receive(1);
            stars.Draw(ref frame, view);
            Require(Count(rows, 3500, 3511) == (i < 4 ? 12 : 0), "duplicate response emitted new stars");
#if !NOVA_PACK_ONLY
            var state = JsonSerializer.SerializeToElement(stars.State, Json);
            Require(state.GetProperty("requested").GetInt32() == (i == 0 ? 12 : 0), "duplicate emitter request");
#endif
        }
        rows[2] = 0;
        BadgeArtwork.Draw(ref frame, view, "rejected", false, true);
        Require(Count(rows, 3400, 3499) > 0 && Count(rows, 3500, 3511) == 0, "denial art");
    }

    private static void PresentationIntervals(string root)
    {
        var sim = Run("LRLRLRRL", true, 6);
        uint[] Interval(string name, ulong? visibleMs, ulong frameMs, bool deferred = false)
        {
            int samples = 0;
            ulong Read() { ++samples; return visibleMs!.Value * 1_000_000; }
            var save = Path.Combine(root, name);
            using var panel = new BadgePanel(save, visibleMs.HasValue ? Read : null);
            Draw(panel, sim);
            var birth = Draw(panel, sim, "+-", ms: deferred ? 0u : 10u, shown: false);
            if (deferred)
            {
                Require(Count(birth, 3500, 3511) == 0, "zero-step credit emitted early");
                panel.Presented(seq);
                birth = Draw(panel, sim, ms: 500, shown: false);
            }
            Require(samples == 0 && Count(birth, 3500, 3511) == 12, "burst consumed time before presentation");
            panel.Presented(seq);
            // The actual host retries a draw, never the underlying operation.
            panel.Presented(seq);
            var first = Draw(panel, sim, "+-", ms: frameMs);
            int expectedSamples = visibleMs.HasValue ? 1 : 0;
            Require(samples == expectedSamples, "missing first visible interval");
            ulong age = Math.Min(visibleMs ?? frameMs, frameMs);
            Require(Count(first, 3500, 3511) == (age < 500 ? 12 : 0), "incorrect visible lifetime");
            if (age == 0) Require(first.AsSpan().SequenceEqual(birth), "zero step changed the image");
            if (age == 125) Require(!first.AsSpan().SequenceEqual(birth), "no visible expansion");
            if (age < 500)
            {
                Require(Count(Draw(panel, sim, ms: 499 - age), 3500, 3511) == 12, "premature expiry");
                Require(Count(Draw(panel, sim, ms: 1), 3500, 3511) == 0, "long frame was ignored");
            }
            Require(Count(Draw(panel, sim, ms: 1), 3500, 3511) == 0, "expired burst reappeared");
            Require(samples == expectedSamples, "ordinary frames used the first-presentation adjustment");
            Require(new BadgeAccount(save).ReadReceipt() is { Requests: 1, Balance: 1, Credited: false },
                    "presentation duplicated the receipt");
            return first;
        }

        // A 500 ms step is still a 500 ms step for a controlled clock. In a
        // real window its first part can have elapsed entirely before display.
        Interval("controlled500", null, 500);
        Interval("controlled501", null, 501);
        Interval("late", 500, 500);
        var origin = Interval("controlled0", null, 0);
        var expanded = Interval("controlled125", null, 125);
        Require(origin.AsSpan().SequenceEqual(Interval("slow", 0, 500)), "pre-display time advanced the burst");
        Require(expanded.AsSpan().SequenceEqual(Interval("visible", 125, 500)), "wrong first 125 ms");
        Require(expanded.AsSpan().SequenceEqual(Interval("bounded", 500, 125)), "interval exceeded frame time");
        Require(origin.AsSpan().SequenceEqual(Interval("deferred", 0, 500, true)), "deferred birth aged early");
    }

    private static int Main(string[] args)
    {
        string root = args[0];
        if (args.Length == 2)
        {
            var account = new BadgeAccount(root);
            var first = account.ReadReceipt();
            var replay = account.ReadReceipt();
            Require(first == replay && !replay.Credited, "replay emitted or changed the receipt");
            if (args[1] != "-") Require(replay.RequestId == args[1], "wrong receipt");
            Console.WriteLine(JsonSerializer.Serialize(replay, Json));
            return 0;
        }
        Route(Path.Combine(root, "five"), "LRLRLLRL", false, 5);
        Route(Path.Combine(root, "six"), "LRLRLRRL", true, 6);
        Route(Path.Combine(root, "seven"), "LRLRLRLL", true, 7);
        Route(Path.Combine(root, "eight"), "LRLRLRLR", true, 8);
        Locked(Path.Combine(root, "locked"));
        DuplicateReceipt();
        PresentationIntervals(Path.Combine(root, "intervals"));
        File.WriteAllText(Path.Combine(root, "frames.json"), JsonSerializer.Serialize(frames, Json));
        Console.WriteLine(JsonSerializer.Serialize(new { ok = true, frames = frames.Count, checks }));
        return 0;
    }
}
