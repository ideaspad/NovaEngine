#nullable enable
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Threading;
using Desktop;
using Project;
using Nova.Gameplay;

internal static partial class TestAsync
{
    private static int flushed;
    private static readonly List<(string Temp, string Target)> published = [];
    private static readonly List<object> prepared = [];
    private static readonly string[] Order = ["credential", "ledger", "ledger", "progress", "credential"];

    // Called immediately after a real rename in the external copy only.
    internal static void Moved(string temp, string target)
    {
        Observe("moved");
        lock (published) published.Add((temp, target));
    }

    private static Dictionary<string, byte[]> Snapshot(string save, string pattern)
    {
        string dir = Path.Combine(save, "badge");
        return Directory.EnumerateFiles(dir, pattern, SearchOption.AllDirectories)
            .ToDictionary(path => Path.GetRelativePath(dir, path).Replace('\\', '/'), File.ReadAllBytes);
    }

    private static void Unchanged(string save, Dictionary<string, byte[]> before)
    {
        var current = Snapshot(save, "*.json");
        Require(current.Count == 3 && before.Count == 3 &&
                before.All(item => current[item.Key].AsSpan().SequenceEqual(item.Value)),
                "an unsubmitted candidate changed a published record");
    }

    private static void Clean(string save)
    {
        Require(SpinWait.SpinUntil(() => !Directory.EnumerateFiles(save, "*.tmp",
                    SearchOption.AllDirectories).Any(), 5000), "orphaned candidate");
    }

    private static Dictionary<string, byte[]> ReadyDrafts(string save, int before)
    {
        Dictionary<string, byte[]>? images = null;
        Require(SpinWait.SpinUntil(() =>
        {
            if (Volatile.Read(ref flushed) < before + 5) return false;
            // The observer runs before the using declaration releases FileShare.None.
            try { images = Snapshot(save, "*.tmp"); }
            catch (IOException) { return false; }
            return images.Count == 5;
        }, 5000), "missing five closed candidates");
        Require(flushed == before + 5, "extra candidate flush");
        return images!;
    }

    // Follow the production trigger across the last two seconds of simulated
    // play. Do not sleep two seconds or assign simulation time to disk work.
    private static double LastWave(BadgePanel panel, int gems)
    {
        var flight = new Simulation();
        string route = gems switch { 6 => "LRLRLRRL", 7 => "LRLRLRLL", _ => "LRLRLRLR" };
        int calls = 0;
        double worst = 0;
        for (int tick = 0; tick < 2500; ++tick)
        {
            if (tick < 2400 && tick % 300 == 0) flight.Select(route[tick / 300] == 'L' ? 0 : 1);
            flight.Step(.01f);
            if (flight.SafeLane >= 0 || flight.Won || flight.Lost) continue;
            Require(flight.Gems == gems, "unstable final crystal count");
            long begin = Stopwatch.GetTimestamp();
            panel.Prime(flight.Gems);
            worst = Math.Max(worst, Stopwatch.GetElapsedTime(begin).TotalMilliseconds);
            ++calls;
        }
        Require(calls == 200 && flight.Won && flight.Gems == gems, "missing last-wave preparation");
        return worst;
    }

    private static void CheckDrafts(string save, int gems, bool accepted, int holdMs, bool corrupt)
    {
        using var panel = new BadgePanel(save, () => 10_000_000, realtime: true);
        var original = Snapshot(save, "*.json");
        int prior = claims, writes = flushed, renames = published.Count, frames = 0;
        maxUpdate = 0;
        if (holdMs > 0) Arm("flush");
        long prime = Stopwatch.GetTimestamp();
        double primeCallMs = LastWave(panel, gems);
        Require(primeCallMs < 750, "prime waited on the UI thread");
        if (holdMs > 0)
        {
            Require(entered.Wait(3000), "preparation did not start");
            var wait = Stopwatch.StartNew();
            do
            {
                var waiting = Draw(panel, gems);
                Require(waiting.Face is Check or Claim && waiting.Stars == 0, "unearned candidate feedback");
                ++frames;
                Thread.Sleep(4);
            } while (wait.ElapsedMilliseconds < holdMs);
            Require(frames >= 4 && flushed == writes, "preparation blocked frame progression");
            Release();
        }
        var images = ReadyDrafts(save, writes);
        double preparationMs = Stopwatch.GetElapsedTime(prime).TotalMilliseconds;
        Require(Await(panel, gems, Claim).Stars == 0, "unexpected stars before click");
        Unchanged(save, original);
        Require(prior == claims && published.Count == renames, "speculative request or rename");
        if (corrupt)
        {
            // Preserve file length and corrupt the final client image, so
            // validating just the first credential or ledger cannot suffice.
            string key = images.Keys.Single(k => k.StartsWith("client/progress.json.", StringComparison.Ordinal));
            byte[] damaged = (byte[])images[key].Clone();
            damaged[^1] ^= 1;
            File.WriteAllBytes(Path.Combine(save, "badge", key), damaged);
        }
        var down = Draw(panel, gems, EdgeKind.Capture);
        Require(down.Face == Claim && claims == prior && published.Count == renames, "pressed too early");
        Unchanged(save, original);
        long release = Stopwatch.GetTimestamp();
        Require(Draw(panel, gems, EdgeKind.Uncapture) == down, "unexpected release image");
        var final = Await(panel, gems, accepted ? Owned : Denied, Claim, down.Y);
        double elapsedMs = Stopwatch.GetElapsedTime(release).TotalMilliseconds;
        Require(claims == prior + 1 && final.Stars == (accepted ? 12 : 0), "claim or burst count");
        double claimMs = Stopwatch.GetElapsedTime(release, beginClaim).TotalMilliseconds;
        double publishedMs = Stopwatch.GetElapsedTime(release, lastMove).TotalMilliseconds;
        Require(0 <= claimMs && claimMs <= publishedMs && publishedMs <= elapsedMs,
                "invalid publication boundary");
        var moves = published.Skip(renames).ToArray();
        Require(moves.Select(m => Path.GetFileNameWithoutExtension(m.Target)).SequenceEqual(Order),
                "wrong candidate publication order");
        var sources = moves.Select(m => Path.GetRelativePath(Path.Combine(save, "badge"), m.Temp)
                                        .Replace('\\', '/')).ToArray();
        int newFlushes = flushed - writes - 5;
        Require(newFlushes == (corrupt ? 5 : 0) && sources.Distinct().Count() == 5 &&
                sources.All(k => images.ContainsKey(k) != corrupt), "wrong reuse or fallback");
        Require(maxUpdate < 750 && elapsedMs <= 750, $"slow prepared claim {elapsedMs} ms");
        Require(Await(panel, gems, final.Face).Face == final.Face, "outcome reverted");
        Audit(save, accepted);
        prepared.Add(new { name = Path.GetFileName(save), gems, accepted, holdMs, frames, primeCallMs,
                           preparationMs, elapsedMs, claimMs, publishedMs, maxUpdate, corrupt,
                           newFlushes, sources, images });
    }

    private static void Abandon(string save, bool reset)
    {
        int prior = claims;
        Dictionary<string, byte[]> original;
        using (var panel = new BadgePanel(save, realtime: true))
        {
            int before = flushed;
            original = Snapshot(save, "*.json");
            panel.Prime(8);
            ReadyDrafts(save, before);
            Await(panel, 8, Claim);
            Draw(panel, 8, EdgeKind.Capture);
            panel.CancelInput();
            Require(Draw(panel, 8, EdgeKind.Uncapture).Face == Claim, "cancel submitted");
            Unchanged(save, original);
            if (reset)
            {
                panel.Reset();
                Clean(save);
            }
        }
        Clean(save);
        Unchanged(save, original);
        using var again = Open(save);
        Require(claims == prior, "reopen sent candidate");
        Unchanged(save, original);
    }

    private static void Replaced(string save)
    {
        using var panel = new BadgePanel(save, realtime: true);
        int before = flushed;
        panel.Prime(8);
        ReadyDrafts(save, before);
        Await(panel, 8, Claim);
        // A different writer can finalize a request after the victory frame.
        var result = new BadgeAccount(save).Claim(8);
        Require(result.Credited, "competing claim not accepted");
        var original = Snapshot(save, "*.json");
        Draw(panel, 8, EdgeKind.Capture);
        Draw(panel, 8, EdgeKind.Uncapture);
        Require(Await(panel, 8, Owned, Claim).Stars == 0, "stale draft credited twice");
        Clean(save);
        Unchanged(save, original);
        Audit(save);
    }

    private static void CancelDuringFlush(string save)
    {
        using var panel = new BadgePanel(save, realtime: true);
        var original = Snapshot(save, "*.json");
        Arm("flush");
        panel.Prime(8);
        Require(entered.Wait(3000), "missing unfinished preparation");
        panel.Reset();
        Release();
        panel.Dispose();
        Clean(save);
        Unchanged(save, original);
    }

    private static object ClickDuringFlush(string save, bool close)
    {
        using var panel = new BadgePanel(save, realtime: true);
        int prior = claims, writes = flushed, renames = published.Count;
        var original = Snapshot(save, "*.json");
        Arm("flush");
        panel.Prime(8);
        Require(entered.Wait(3000), "missing in-flight preparation");
        Await(panel, 8, Claim);
        var down = Draw(panel, 8, EdgeKind.Capture);
        var watch = Stopwatch.StartNew();
        Require(Draw(panel, 8, EdgeKind.Uncapture) == down, "changed busy face while preparing");
        for (int i = 0; i < 8; ++i)
            Require(Draw(panel, 8, i % 2 == 0 ? EdgeKind.Capture : EdgeKind.Uncapture) == down,
                    "duplicate press changed preparation");
        Require(claims == prior && flushed == writes && published.Count == renames,
                "claim did not wait for its private writes");
        Unchanged(save, original);
        if (close)
        {
            var unlock = new Thread(() => { Thread.Sleep(80); Release(); });
            unlock.Start();
            panel.Dispose();
            Require(resume.IsSet && published.Count == renames + 5, "close returned before publish");
            unlock.Join();
        }
        else
        {
            Release();
            Require(Await(panel, 8, Owned, Claim, down.Y).Stars == 12, "waiting click lost its feedback");
        }
        double ms = watch.Elapsed.TotalMilliseconds;
        Require(claims == prior + 1 && flushed == writes + 5 && published.Count == renames + 5,
                "click restarted the preparation or duplicated delivery");
        Require(close || ms <= 750, $"late in-flight feedback {ms} ms");
        Audit(save);
        return new { close, ms };
    }

    private static void ChangedGems(string save)
    {
        var store = new BadgeAccount(save);
        Require(store.ReadReceipt().Status == "unclaimed", "dirty account");
        int prior = flushed;
        using (var draft = store.PrepareClaim(6))
        {
            Require(draft != null && flushed == prior + 5, "missing six-gem preparation");
            Require(store.Claim(8, draft).Credited && flushed == prior + 10,
                    "wrong crystal count reused");
        }
        Audit(save);
    }

    private static void RetryDenied(string save)
    {
        using var panel = new BadgePanel(save, realtime: true);
        foreach (int gems in new[] { 6, 8 })
        {
            int before = flushed;
            panel.Prime(gems);
            ReadyDrafts(save, before);
            Await(panel, gems, Claim);
            Draw(panel, gems, EdgeKind.Capture);
            Draw(panel, gems, EdgeKind.Uncapture);
            var answer = Await(panel, gems, gems == 8 ? Owned : Denied, Claim);
            Require(answer.Stars == (gems == 8 ? 12 : 0) && flushed == before + 5, "retry was not reused");
            if (gems == 6)
            {
                Audit(save, false);
                panel.Reset();
            }
        }
        Clean(save);
        Require(new BadgeAccount(save).ReadReceipt() is { Requests: 2, Balance: 1, Credited: false },
                "refusal consumed eligibility or duplicate grant");
    }

    private static void PrimeCases(int minimum)
    {
        string Save(string name) => Path.Combine(root, name);
        foreach (int gems in new[] { 6, 7, 8 })
            CheckDrafts(Save($"ready-{gems}"), gems, gems >= minimum, gems == 8 ? 800 : 0, false);
        CheckDrafts(Save("corrupt"), 8, true, 0, true);
        Abandon(Save("reset"), true);
        Abandon(Save("exit"), false);
        CancelDuringFlush(Save("cancel"));
        var inFlight = new[] { ClickDuringFlush(Save("click"), false), ClickDuringFlush(Save("close"), true) };
        ChangedGems(Save("changed"));
        Replaced(Save("external"));
        if (minimum == 8) RetryDenied(Save("retry"));
        Console.WriteLine(JsonSerializer.Serialize(new { checks, frames = seq, claims, reads, prepared, inFlight }));
    }
}
