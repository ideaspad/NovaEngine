#nullable enable
using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.CompilerServices;
using System.Security.Cryptography;
using System.Text.Json;
using Desktop;
using Nova.Gameplay;

namespace Live;

// One World across all flights. Use real gameplay, including pause, restart,
// and the 150 ms frame cap. There is no window or presentation receipt here.
internal sealed class Runner : IDisposable
{
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    private readonly FlightLoop game;
    private Board? legacy;
    private readonly ulong[] gaps;
    private const int BufferWords = 3 + GameFrame.MaxSprites * 10;
    private readonly uint[] input = new uint[9 + 64 * 4], output = new uint[BufferWords];
    private readonly uint[] original = new uint[BufferWords], replay = new uint[BufferWords];
    private readonly WeakReference[] oldBattles, oldHomes;
    private readonly StreamWriter journal = new("samples.jsonl") { AutoFlush = true };
    private ulong now, captured, sequence, compressed, activeNs, holds, stalledNs;
    private int frames, compared, paired, peak, measured, stalls, redraws;
    private int wins, losses, outcomes, replays, homeCount, gestures, interleaved, pushes, releases;
    private int maxBodies, maxEffects, maxHistory, longest, gcs;
    private double maxDrift;
    private string phase = "start";
    private object? state;
    private readonly int runs;
    private readonly long allocationsAtStart = GC.GetAllocatedBytesForCurrentThread();
    private long managedMin = long.MaxValue, managedMax, managedFirst, managedEnd;

    [UnsafeAccessor(UnsafeAccessorKind.Field, Name = "sim")]
    private static extern ref Simulation SimOf(Board board);
    [UnsafeAccessor(UnsafeAccessorKind.Field, Name = "screen")]
    private static extern ref Screen StateOf(Board board);

    internal Runner(string cases, string profile, ulong[] dt, int count)
    {
        gaps = dt;
        runs = count;
        // Allocate the observation handles before measuring retained memory.
        oldBattles = Enumerable.Range(0, count).Select(_ => new WeakReference(null)).ToArray();
        oldHomes = Enumerable.Range(0, count).Select(_ => new WeakReference(null)).ToArray();
        const string stage = "speed-80";
#if NOVA_PACK_ONLY
        var result=JsonElement.Parse(File.ReadAllBytes(Path.Combine(cases,"result.json")));
        string revision=result.GetProperty("cases").GetProperty(stage).GetProperty("contentRevision").GetString()!;
        string build=Convert.ToHexStringLower(SHA256.HashData(File.ReadAllBytes(Path.Combine(AppContext.BaseDirectory,"Game.Factory.dll"))));
        game=new(Path.Combine(cases,"player",stage),revision,build);
#else
        game = new(Path.Combine(cases, "sources", stage));
#endif
        game.Outcome = won =>
        {
            ++outcomes;
            if (won) ++wins;
            else ++losses;
        };
        journal.WriteLine(JsonSerializer.Serialize(new
        {
            profile,
            runs,
            samples = gaps.Length,
            minimum = gaps.Min(),
            maximum = gaps.Max(),
            timing = "adjacent perf_counter_ns captured in two S3 window runs; CPU replay, no presentation"
        }, Json));
        Frame();
        Check(game.ScreenName == "Hangar", "initial home");
    }

    private static Edge Down(int code, int x, int y) => new(EdgeKind.Capture, (uint)code, true, x, y, true);
    private static Edge Up(int code, int x, int y) => new(EdgeKind.Uncapture, (uint)code, true, x, y, true);
    private void Check(bool ok, string why)
    {
        if (ok) return;
        File.WriteAllText("first-failure.json", JsonSerializer.Serialize(new
        {
            phase,
            why,
            frames,
            now,
            compared,
            homeCount,
            state,
            captured,
            input = input.Take(9 + 4 * (int)input[4]),
            output = output.Take(3 + 10 * (int)output[2]),
            original = original.Take(3 + 10 * (int)original[2])
        }, Json));
        throw new InvalidOperationException($"{phase}, frame {frames}: {why}");
    }

    private void Frame(ReadOnlySpan<Edge> events = default, ulong? forced = null)
    {
        ulong dt = forced ?? gaps[sequence++ % (ulong)gaps.Length];
        if (forced.HasValue)
        {
            ++stalls;
            stalledNs += dt;
        }
        else ++measured;
        now += dt;
        input[0] = 0x4e470002; input[1] = 960; input[2] = 540; input[4] = (uint)events.Length;
        int i = 9;
        foreach (var e in events)
        {
            ulong bit = 1UL << (int)e.Code;
            if (e.Kind == EdgeKind.Capture)
            {
                ++pushes;
                if (captured != 0) ++interleaved;
                captured |= bit;
            }
            if (e.Kind == EdgeKind.Uncapture) { ++releases; captured &= ~bit; }
            input[i++] = (uint)e.Kind | 256u | 512u; input[i++] = e.Code;
            input[i++] = (uint)e.X; input[i++] = (uint)e.Y;
        }
        input[7] = (uint)captured; input[8] = (uint)(captured >> 32);
        output[0] = input[0]; output[1] = output[2] = 0;
        var f = FlightLoop.Borrow(default, now, dt, input, output);
        var previous = game.ScreenName;
        int prev = game.Ticks, updates = game.Advances;
        state = game.Step(ref f);
        ++frames;
        Check(game.Ended == (ulong)frames, "missing EndFrame");
        game.FrameAccepted();
        Check(game.Accepted!.Value.Frame == (ulong)frames, "stale acceptance");
        peak = Math.Max(peak, f.SpriteCount);
        maxHistory = Math.Max(maxHistory, game.Requests.Count);
        Check(f.SpriteCount is >= 1 and <= 128, "command count");
        Check(game.World.Scenes.Loaded.Count == 1 && game.World.Scenes.CleanupFailures.Count == 0 &&
              game.Requests.Count <= 32, "scene lifetime");
        if (frames % 23 == 0)
        {
            replay[0] = input[0]; replay[1] = replay[2] = 0;
            var redraw = FlightLoop.Borrow(default, now + 100, 100, input, replay);
            int n = 3 + f.SpriteCount * 10;
            Check(ReferenceEquals(game.Redraw(ref redraw), state) && output.AsSpan(0, n).SequenceEqual(replay.AsSpan(0, n)) &&
                  game.Ended == (ulong)frames, "redraw changed data");
            ++redraws;
        }
        if (game.Battle == null)
        {
            legacy = null;
            Check(game.Hangar!.Ships.Count == 3, "hangar population");
            return;
        }
        if (previous == "Paused" || game.ScreenName == "Paused")
        {
            Check(game.Ticks == prev && game.Advances == updates, "pause or resume advanced simulation");
            ++holds;
        }
        if (previous == "Playing" && game.ScreenName is "Playing" or "Lost" or "Won")
        {
            Check(game.Ticks >= prev && game.Ticks - prev <= 15, "battle did not respect 150ms cap");
            activeNs += Math.Min(dt, 150_000_000UL);
            if (dt > 150_000_000UL) compressed += dt - 150_000_000UL;
        }

        // Start the original title on the exact frame the mission first appears.
        // Time spent on a different scene is not part of the original title clock.
        if (legacy == null)
        {
            Check(game.Ticks == 0 && game.ScreenName == "Playing", "not a fresh flight");
            legacy = new();
            FlightRoute.Click("Replay").WriteInput(input);
            dt = 0;
        }
        original[0] = input[0]; original[1] = original[2] = 0;
        var reference = FlightLoop.Borrow(default, now, dt, input, original);
        legacy.Update(ref reference);
        var expected = SimOf(legacy);
        var sim = game.Battle.Sim;
        maxBodies = Math.Max(maxBodies, sim.Bodies.Length);
        maxEffects = Math.Max(maxEffects, sim.Effects.Length);
        Check(game.Battle.State == StateOf(legacy) && sim.Elapsed == expected.Elapsed && sim.Lane == expected.Lane &&
              sim.PlayerId == expected.PlayerId && sim.PlayerX == expected.PlayerX &&
              sim.Score == expected.Score && sim.Shield == expected.Shield && sim.Gems == expected.Gems &&
              sim.Lives == expected.Lives && sim.Lost == expected.Lost && sim.Won == expected.Won &&
              sim.Bodies.SequenceEqual(expected.Bodies) && sim.Effects.SequenceEqual(expected.Effects),
              "diverged from original physics or multi-touch controls");
        int extra = sim.Lost || sim.Won ? 9 : 0;
        Check(f.SpriteCount == reference.SpriteCount + extra &&
              output.AsSpan(3, 10 * reference.SpriteCount).SequenceEqual(original.AsSpan(3, 10 * reference.SpriteCount)),
              "original draw changed");
        ++compared;
    }

    private void Idle(int count)
    {
        for (int i = 0; i < count; ++i) Frame();
    }

    private void Tap(int x, int y, int delay = 1, int code = 1)
    {
        Frame([Down(code, x, y)]);
        Idle(delay);
        Frame([Up(code, x, y)]);
        ++gestures;
    }

    private void Home(int index, int idle)
    {
        phase = "hangar " + index;
        Check(game.ScreenName == "Hangar" && captured == 0 && game.Main.IsLoaded, "bad landing");
        var home = game.Hangar!;
        Idle(51);
        foreach (var ship in home.Ships)
        {
            maxDrift = Math.Max(maxDrift, Math.Abs(ship.Dx - .5f * ship.Motor.Speed));
            Check(Math.Abs(ship.Dx - .5f * ship.Motor.Speed) < .001f, "inaccurate service distance");
        }
        uint[] image = output.ToArray();
        Idle(idle);
        Check(image.AsSpan().SequenceEqual(output), "hangar changed after half-second");
        int requests = game.Requests.Count;
        // Release outside the launch control must not activate.
        Frame([Down(1, 480, 490)]); Frame([Up(1, 120, 20)]);
        Check(game.Hangar == home && game.Requests.Count == requests, "drag-out launched");
        bool delayed = index % 7 == 2;
        if (delayed) game.HoldNext = true;
        Frame([Down(1, 480, 490)]);
        Frame([Down(2, 320, 100)]);
        Frame([Up(1, 480, 490)]);
        if (delayed)
        {
            Idle(3);
            Check(game.Hangar == home && game.Complete(game.LastId), "loading broke a frame");
            Frame();
        }
        Frame([Up(2, 320, 100)]);
        Check(game.ScreenName == "Playing" && !home.Owner.IsLoaded && home.Ships.All(s => !s.Motor.IsAlive) &&
              game.Battle!.Sim.Lane == 0, "old pointer crossed launch");
        oldHomes[index].Target = home.Owner;
    }

    private void RunBattle(int round, string route, bool stall)
    {
        phase = "battle " + round;
        var sim = game.Battle!.Sim;
        int initialOutcomes = outcomes;
        int startFrame = frames;
        Check(game.ScreenName == "Playing" && sim.Shield && sim.Lives == 3 && sim.Gems == 0 && sim.Lane == 0, "replay state");
        bool paused = false, dragged = false;
        int next = 0;
        while (game.ScreenName == "Playing")
        {
            Check(frames - startFrame < 5500, "battle stuck");
            if (next < 8 && game.Ticks >= next * 300)
            {
                int x = route[next++] == 'L' ? 336 : 624;
                Frame([Down(1, x, 446)]);
                if (next == 2)
                {
                    Frame([Down(2, 902, 45)]);
                    Frame([Up(2, 902, 45)]);
                    Check(game.ScreenName == "Paused", "pause while steering");
                    Frame([Up(1, x, 446)]);
                    int frozen = game.Ticks;
                    Frame([Down(1, 480, 366)]); Frame([Down(2, 120, 100)]);
                    Idle(5 + round % 9);
                    if (stall) Frame(forced: 15_246_813_579);
                    Frame([Up(2, 120, 100)]);
                    Check(game.ScreenName == "Paused" && frozen == game.Ticks, "pause drift");
                    Frame([Up(1, 480, 366)]);
                    Check(game.ScreenName == "Playing" && frozen == game.Ticks, "resume");
                    paused = true;
                }
                else
                {
                    Idle(round % 3);
                    Frame([Up(1, x, 446)]);
                }
                ++paired;
                continue;
            }
            // Cancel a captured pause via a release over gameplay.
            if (!dragged && game.Ticks > 62)
            {
                Frame([Down(1, 902, 45)]); Idle(2); Frame([Up(1, 300, 350)]);
                Check(game.ScreenName == "Playing" && sim.Lane == (route[0] == 'L' ? 0 : 1), "lost cancel or leaked control");
                dragged = true;
                if (stall)
                {
                    Frame(forced: 0);
                    Frame(forced: 1);
                    Frame(forced: 150_000_001);
                    Frame(forced: 800_000_000);
                    Frame(forced: 4_000_000_000);
                }
            }
            else Frame();
        }
        longest = Math.Max(longest, frames - startFrame);
        Check(outcomes == initialOutcomes + 1 && paused && dragged && captured == 0, "outcome/capture");
        bool expected = route == "LRLRLRLR" || route == "LRLRLRRL";
        int gems = route switch { "LRLRLRLR" => 8, "LRLRLRRL" => 6, "LRLRLLRL" => 5, "RLRLRLRL" => 0, _ => -1 };
        Check(sim.Won == expected && sim.Gems == gems && game.Ticks == (route == "RLRLRLRL" ? 1100 : 2500),
              "route result or timing");
        Idle(2 + round % 7);
        Check(outcomes == initialOutcomes + 1, "duplicate settlement");
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private void Session(int i, bool extended)
    {
        Home(i, extended ? 82000 : i % 24);
        var battle = game.Battle!;
        oldBattles[i].Target = battle;
        string[] cases = ["LRLRLRLR", "LRLRLRRL", "LRLRLLRL", "RLRLRLRL"];
        int count = i % 16 == 0 ? 7 : 2;
        for (int n = 0; n < count; ++n)
        {
            if (n != 0)
            {
                phase = "again";
                uint player = battle.Sim.PlayerId;
                Tap(480, 366, 2);
                Check(battle.Sim.PlayerId != player && game.Ticks == 0 && game.Battle == battle, "new identity");
                ++replays;
            }
            RunBattle(i * 7 + n, cases[(i + n) % 4], (i * 7 + n) % 23 == 0);
        }
        phase = "return";
        Tap(480, 490, 3);
        Check(!battle.IsAlive && !battle.GameObject.Scene!.IsLoaded &&
              game.ScreenName == "Hangar" && game.Hangar!.Ships.All(s => s.Dx == 0), "return or clean destination");
        ++homeCount;
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private void Snapshot()
    {
        GC.Collect(); GC.WaitForPendingFinalizers(); GC.Collect();
        long live = GC.GetTotalMemory(true);
        ++gcs;
        if (homeCount >= 32)
        {
            managedMin = Math.Min(managedMin, live); managedMax = Math.Max(managedMax, live);
            if (managedFirst == 0) managedFirst = live;
            managedEnd = live;
        }
        var retainedBattles = oldBattles.Count(r => r.IsAlive);
        var retainedHomes = oldHomes.Count(r => r.IsAlive);
        // Thirty-two recent transition diagnostics can own 16 completed
        // round trips. Allow one extra reference on an active JIT stack.
        bool stale = oldBattles.Take(Math.Max(0, homeCount - 17)).Any(r => r.IsAlive) ||
                   oldHomes.Take(Math.Max(0, homeCount - 17)).Any(r => r.IsAlive);
        using var proc = Process.GetCurrentProcess();
        var sample = new
        {
            homeCount,
            frames,
            compared,
            managed = live,
            workingSet = proc.WorkingSet64,
            allocated = GC.GetAllocatedBytesForCurrentThread() - allocationsAtStart,
            retainedBattles,
            retainedHomes,
            stale,
            liveObjects = game.World.Count,
            history = game.Requests.Count,
            timeNs = now,
            simulationNs = activeNs
        };
        journal.WriteLine(JsonSerializer.Serialize(sample, Json));
        Check(!stale && retainedBattles <= 17 && retainedHomes <= 17, "unbounded retention");
    }

    private void Run()
    {
        var start = Stopwatch.StartNew();
        Snapshot();
        // Halfway through, stay in one hangar for roughly half an hour.
        for (int i = 0; i < runs; i++)
        {
            Session(i, i == runs / 2);
            if (i == 0 || (i + 1) % 8 == 0 || i == runs - 1) Snapshot();
        }
        Check(game.World.Scenes.Loaded.Count == 1 && game.Hangar != null && captured == 0 &&
              pushes == releases && outcomes == runs + replays && wins + losses == outcomes, "final bookkeeping");
        File.WriteAllText("result.json", JsonSerializer.Serialize(new
        {
            ok = true,
            mode = "CPU",
            frames,
            compared,
            redraws,
            peak,
            measured,
            elapsedNs = now,
            activeNs,
            stalls,
            stalledNs,
            compressed,
            holds,
            interleaved,
            pushes,
            releases,
            paired,
            gestures,
            homeCount,
            replays,
            outcomes,
            wins,
            losses,
            maxBodies,
            maxEffects,
            maxHistory,
            longest,
            maxDrift,
            gcs,
            managedMin,
            managedMax,
            managedFirst,
            managedEnd,
            allocated = GC.GetAllocatedBytesForCurrentThread() - allocationsAtStart,
            seconds = start.Elapsed.TotalSeconds
        }, Json));
    }

    public void Dispose()
    {
        game.Dispose();
        journal.Dispose();
    }

    private static void Main(string[] args)
    {
#if !NOVA_PACK_ONLY
        ReadTrace.Run(Path.Combine(args[0], "sources", "speed-80"));
#endif
        var gaps = JsonElement.Parse(File.ReadAllBytes(args[2])).GetProperty("gaps").Deserialize<ulong[]>()!;
        using var runner = new Runner(args[0], args[1], gaps, int.Parse(args[3]));
        runner.Run();
    }
}
