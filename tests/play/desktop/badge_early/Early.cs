#nullable enable
using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Text.Json;
using System.Threading;
using Desktop;
using Nova.Application;
using Nova.Gameplay;
using Nova.Language;

namespace Project;

// A CPU frame driver. Input goes through the real hangar, flight, HUD and badge.
internal static class Early
{
    private const uint Claim = 0xffd16bff, Owned = 0x83f7bbff, Denied = 0xff98abff;
    private static readonly Stopwatch watch = Stopwatch.StartNew();
    private static readonly ManualResetEventSlim entered = new(), release = new();
    private static readonly List<object> queued = [];
    private static readonly List<int> calibration = [];
    private static readonly ConcurrentDictionary<string, byte[]> images = new();
    private static readonly ConcurrentDictionary<string, long> flushed = new();
    private static readonly List<object> moves = [];
    private static readonly uint[] commands = new uint[3 + 10 * GameFrame.MaxSprites];
    private static string mode = "", root = "";
    private static int tick, stars, blocked, during;
    private static long blockedAt, resumedAt, claimAt, verdictAt;
    private static uint face;
    private static ulong frames;
    private static double updateMax;
    private static bool active, hangar;
    private static long Now => watch.ElapsedTicks;
    private static string Key(string path) => Path.GetRelativePath(root, path).Replace('\\', '/');

    private static void Require(bool ok, string reason)
    {
        if (!ok) throw new InvalidDataException(reason);
    }

    // These four calls exist only in the external test copy.
    internal static void Queued(int gems)
    {
        if (active) queued.Add(new { gems, tick, time = Now });
        else calibration.Add(gems);
    }

    internal static void Writing(string temp, byte[] raw)
    {
        if (!active) return;
        Require(images.TryAdd(Key(temp), raw), "duplicate private path");
        if (mode is not ("slow" or "other" or "exit")) return;
        using var json = JsonDocument.Parse(raw);
        var data = json.RootElement.GetProperty("data");
        if (data.TryGetProperty("requests", out var requests)) data = requests[0];
        if (data.GetProperty("crystals").GetInt32() != (mode == "exit" ? 6 : 8) ||
            Interlocked.Exchange(ref blocked, 1) != 0) return;
        blockedAt = Now;
        entered.Set();
        if (mode == "slow") Thread.Sleep(3800);
        else Require(release.Wait(15000), "another preparation or the UI waited for this batch");
        Interlocked.Exchange(ref resumedAt, Now);
    }

    internal static void Flushed(string temp)
    {
        if (active) Require(flushed.TryAdd(Key(temp), Now), "duplicate flush");
    }

    internal static void Moved(string temp, string target)
    {
        if (!active) return;
        string source = Key(temp);
        Require(claimAt > 0 && flushed.ContainsKey(source), "premature publication");
        moves.Add(new { source, target = Key(target), time = Now });
    }

    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame Borrow(Session session, ulong now, ulong dt, ReadOnlySpan<uint> input,
                                          Span<uint> commands);

    private static void Tick(Game game, EdgeKind? edge = null, uint x = 0, uint y = 0)
    {
        const ulong step = 10_000_000;
        uint[] input = [0x4e470002, 960, 540, 0, edge.HasValue ? 1u : 0u, 0, 0,
                        edge == EdgeKind.Capture ? 2u : 0u, 0, 256u | (uint)edge.GetValueOrDefault(), 1, x, y];
        commands[0] = input[0];
        commands[1] = commands[2] = 0;
        var frame = Borrow(default, ++frames * step, step, input.AsSpan(0, edge.HasValue ? 13 : 9), commands);
        long begin = Now;
        game.Update(ref frame);
        game.Presented(frames);
        if (tick > 0) updateMax = Math.Max(updateMax, Stopwatch.GetElapsedTime(begin, Now).TotalMilliseconds);
        if (entered.IsSet && Interlocked.Read(ref resumedAt) == 0) ++during;
        face = 0;
        stars = 0;
        hangar = false;
        for (int i = 3; i < 3 + 10 * frame.SpriteCount; i += 10)
        {
            uint tag = commands[i + 7];
            if (tag == 3101 && commands[i + 8] == 8) hangar = true;
            if (tag == 3406) face = commands[i + 6];
            if (tag is >= 3500 and <= 3511) ++stars;
        }
        if (face is Owned or Denied)
        {
            Require(claimAt > 0 && moves.Count == 5 && stars == (face == Owned ? 12 : 0),
                    "incorrect verdict or early feedback");
            if (verdictAt == 0) verdictAt = Now;
        }
        else Require(stars == 0, "early credit feedback");
    }

    private static void Tap(Game game, uint x, uint y)
    {
        Tick(game, EdgeKind.Capture, x, y);
        Tick(game, EdgeKind.Uncapture, x, y);
    }

    private static void Play(Game game, string route)
    {
        Tick(game);
        Require(hangar, "no initial hangar");
        Tap(game, 480, 490);
        for (int i = 0; i < 8 && hangar; ++i) Tick(game);
        Require(!hangar, "launch failed");
        var mission = (Mission)typeof(Game).GetField("mission", BindingFlags.NonPublic | BindingFlags.Instance)!
            .GetValue(game)!;
        long pace = 0;
        for (tick = 1; tick <= 2500; ++tick)
        {
            int index = tick - 1;
            if (index < 2400 && index % 300 < 2)
                Tick(game, index % 300 == 0 ? EdgeKind.Capture : EdgeKind.Uncapture,
                     route[index / 300] == 'L' ? 336u : 624u, 400);
            else Tick(game);
            Require(Math.Abs(mission.Sim.Elapsed * 100 - tick) < .01, "different flight tick");
            if (mode == "exit" && tick == 1200)
            {
                Require(entered.Wait(5000), "exit did not overlap a real write");
                return;
            }
            if (mode == "slow" && tick >= 1700)
            {
                if (tick == 1700) pace = Now;
                long deadline = pace + (tick - 1700) * Stopwatch.Frequency / 100;
                while (Now < deadline) Thread.Sleep(1);
            }
            if (mode != "slow" && tick == 2499)
            {
                // Accelerated routes exercise publication from ready drafts. The slow route
                // alone measures the real lead time and never waits for a draft here.
                int expected = queued.Count * 5 - (mode == "other" ? 1 : 0);
                Require(SpinWait.SpinUntil(() => flushed.Count == expected, 12000), "draft timeout");
                if (mode == "other") Require(entered.IsSet, "other batch never blocked");
            }
        }
        Require(mission.Sim.Gems == route.Zip("LRLRLRLR").Count(pair => pair.First == pair.Second),
                "different gems");
        if (mode == "loss")
        {
            Require(mission.Screen == Screen.Lost && face == 0, "loss must not offer claim");
            return;
        }
        Require(mission.Screen == Screen.Won, "missing victory");
        long start = Now;
        while (face != Claim)
        {
            Require(Stopwatch.GetElapsedTime(start, Now).TotalSeconds < 5, "claim did not become available");
            Tick(game);
            Thread.Sleep(1);
        }
    }

    private static void CaptureSave(string path, string phase)
    {
        string copy = Path.Combine(path, phase);
        Directory.CreateDirectory(copy);
        foreach (string file in Directory.GetFiles(root, "*.json", SearchOption.AllDirectories))
            File.Copy(file, Path.Combine(copy, Path.GetFileName(file)));
    }

    private static object Sweep(string save)
    {
        var winners = new List<object>();
        for (int mask = 0; mask < 256; ++mask)
        {
            var sim = new Simulation();
            int[] preparations = new int[9];
            for (int n = 1; n <= 2500 && !sim.Lost; ++n)
            {
                if (n <= 2400 && n % 300 == 1) sim.Select((mask >> (n / 300)) & 1);
                sim.Step(.01f);
                int remaining = 8 - (n + 100) / 300;
                Require((sim.Elapsed < 20f) == (remaining >= 2) &&
                        sim.SafeLane == (remaining > 0 ? (8 - remaining) % 2 : -1), "different cutoff");
                if (sim.Gems >= 4 && sim.Elapsed < 20f && preparations[sim.Gems + 2] == 0)
                    preparations[sim.Gems + 2] = n;
            }
            if (!sim.Won) continue;
            int due = preparations[sim.Gems];
            Require(due is > 0 and <= 1700, "winning route has no early opportunity");
            winners.Add(new { mask, gems = sim.Gems, due });
        }
        var boundary = new List<object>();
        foreach (float elapsed in new[] { 19.99f, 20f, 20.01f })
        {
            calibration.Clear();
            using var panel = new BadgePanel(Path.Combine(save, "cutoff"), realtime: true);
            for (int gems = 0; gems <= 8; ++gems)
            {
                panel.PrimeFlight(gems, elapsed);
                panel.PrimeFlight(gems, elapsed);
            }
            boundary.Add(new { elapsed, counts = calibration.ToArray() });
        }
        return new { winners, boundary };
    }

    private static void Main(string[] args)
    {
        mode = args[0];
        string save = Path.GetFullPath(args[1]);
        root = Path.Combine(save, "badge");
        using var config = JsonDocument.Parse(File.ReadAllBytes(Path.Combine(args[2], "application.json")));
        string? Field(string name) => config.RootElement.GetProperty(name).GetString();
        var info = new StartInfo(Path.Combine(args[2], Field("content")!), Field("contentPin"),
                                 Field("buildId"), save) { SincePresentationNs = () => 10_000_000 };
        string route = args[3];
        long closeAt, closedAt;
        var game = new Game();
        try
        {
            game.Start(info);
            CaptureSave(save, "empty");
            active = true;
            Play(game, route);
            CaptureSave(save, "before");
            if (mode == "leave")
            {
                Tap(game, 480, 490);
                for (int i = 0; i < 8 && !hangar; ++i) Tick(game);
                Require(hangar, "failed to leave victory");
            }
            if (mode is "loss" or "leave")
                Require(SpinWait.SpinUntil(() =>
                    !Directory.EnumerateFiles(root, "*.tmp", SearchOption.AllDirectories).Any(), 5000),
                    "abandoned flight retained drafts");
            if (mode is not ("loss" or "exit" or "leave" or "unclaimed"))
            {
                Tick(game, EdgeKind.Capture, 757, 366);
                Require(face == Claim && moves.Count == 0, "press must not claim");
                claimAt = Now;
                Tick(game, EdgeKind.Uncapture, 757, 366);
                while (verdictAt == 0)
                {
                    Require(Stopwatch.GetElapsedTime(claimAt, Now).TotalSeconds < 5, "receipt timeout");
                    Thread.Sleep(1);
                    Tick(game);
                }
                if (mode == "other") Require(resumedAt == 0, "another count delayed submission");
                Tap(game, 757, 366);
            }
        }
        finally
        {
            closeAt = Now;
            if (mode == "exit")
                new Thread(() => { Thread.Sleep(250); release.Set(); }).Start();
            else release.Set();
            game.Dispose();
            closedAt = Now;
            active = false;
        }
        Console.WriteLine(JsonSerializer.Serialize(new
        {
            mode, route, frames, face, stars, queued, images, flushed, moves,
            frequency = Stopwatch.Frequency, updateMax, blockedAt, resumedAt, during, claimAt, verdictAt,
            closeAt, closedAt, sweep = mode == "eight" ? Sweep(save) : null
        }));
    }
}
