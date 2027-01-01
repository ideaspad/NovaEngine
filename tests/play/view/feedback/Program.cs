using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using Desktop;
using Nova.Assets;
using Nova.Effects;
using Nova.Gameplay;
using Nova.Language;

namespace Live;

internal static partial class Probe
{
    private const ulong Credit = 9007199254741001;
    private static readonly List<object> Trace = [];

    // Same borrowed CPU command surface as the flight probe. No display or
    // graphics backend participates in this executable.
    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame NewFrame(Session session, ulong now, ulong elapsed,
                                              ReadOnlySpan<uint> input, Span<uint> commands);

    private static void Check(bool value, string why)
    {
        if (!value) throw new InvalidDataException(why);
    }

    private static void Reject(Action action, EffectStatus status)
    {
        try { action(); }
        catch (EffectException ex) when (ex.Status == status)
        {
            Trace.Add(new { rejected = status.ToString() });
            return;
        }
        throw new InvalidDataException($"Expected {status}");
    }

    private static string Hash<T>(ReadOnlySpan<T> values) where T : struct =>
        Convert.ToHexStringLower(SHA256.HashData(MemoryMarshal.AsBytes(values)));

    private static string Hash(EffectSnapshot view) => Hash(view.Particles.Span);

    private static Simulation Finish(string route, int gems, int lives)
    {
        var sim = new Simulation();
        for (int tick = 0; tick < 2500; ++tick)
        {
            if (tick < 2400 && tick % 300 == 0) sim.Select(route[tick / 300] == 'L' ? 0 : 1);
            sim.Step(.01f);
        }
        Check(sim.Elapsed == 25 && sim.Gems == gems && sim.Lives == lives && sim.Won == (gems >= 6) &&
              sim.Lost != sim.Won && sim.Shield == (gems == 8), $"battle {route}");
        Trace.Add(new { route, sim.Elapsed, sim.Gems, sim.Won, sim.Score, sim.Lives, sim.Shield });
        return sim;
    }

    private static string Paint(string name, BadgeFeedback fx, Simulation sim, int submitted,
                                uint width = 960, uint height = 540, int? budget = null, BadgeView? view = null)
    {
        Span<uint> input = stackalloc uint[9], words = stackalloc uint[3 + GameFrame.MaxSprites * 10];
        input.Clear();
        words.Clear();
        input[0] = words[0] = 0x4e470002;
        input[1] = width;
        input[2] = height;
        var frame = NewFrame(default, 0, 0, input, words);
        frame.Draw(1, 0, 0, width, height, texture: 6);
        new Hud().Draw(ref frame, new Viewport(width, height), sim.Won ? Screen.Won : Screen.Lost, sim);
        int bonus = 0;
        for (int i = 0; i < frame.SpriteCount; ++i)
            if (words[3 + 10 * i + 7] is 3016 or 3017) ++bonus;
        Check(bonus == Math.Max(0, sim.Gems - 6), "original crystal bonus markers");
        if (budget is int limit)
            while (frame.RemainingSprites > limit) frame.Draw((uint)frame.SpriteCount + 8000, 0, 0, 1, 1);
        int start = frame.SpriteCount;
        var snapshot = fx.Snapshot;
        var step = fx.Last;
        var fit = view ?? BadgeView.Fit(width, height);
        if (view == null) fx.Overlay(ref frame);
        else fx.Draw(ref frame, fit);
        var draw = fx.LastDraw;
        Check(ReferenceEquals(fx.Snapshot, snapshot) && step == fx.Last, "paint advanced simulation");
        Check(frame.SpriteCount - start == draw.Submitted && (submitted < 0 || draw.Submitted == submitted)
              && draw.Live == snapshot.Particles.Length &&
              draw.Live == draw.Submitted + draw.Clipped + draw.Hidden + draw.BudgetDropped, name);
        var tags = new HashSet<uint>();
        for (int i = start; i < frame.SpriteCount; ++i)
        {
            var row = words.Slice(3 + 10 * i, 10);
            int particle = checked((int)(row[7] - 3500));
            var p = snapshot.Particles.Span[particle];
            var m = MemoryMarshal.Cast<uint, float>(row[..6]);
            float x = fit.X + p.X * fit.Scale, y = fit.Y + p.Y * fit.Scale;
            Check(tags.Add(row[7]) && row[8] == 5 && row[9] == 0 && (row[6] & 255) == (p.Rgba & 255)
                  && m[0] == p.Width * 2 * fit.Scale && m[4] == p.Height * 2 * fit.Scale && m[1] == 0 && m[3] == 0
                  && m[2] == x - m[0] / 2 && m[5] == y - m[4] / 2 && m[2] >= fit.Left && m[5] >= fit.Top
                  && m[2] + m[0] <= fit.Right && m[5] + m[4] <= fit.Bottom, "wrong star command");
        }
        string commands = Hash<uint>(words[..(3 + 10 * frame.SpriteCount)]);
        Trace.Add(new { name, width, height, fit, bonus, commands, draw, step, snapshot.Report,
                        particles = Hash(snapshot), eventId = step.EventId.ToString() });
        return commands;
    }

    private static void CheckBurst(BadgeStep step, ulong id, uint count)
    {
        Check(step.Advanced && step.EventId == id && step.Requested == 12 && step.Accepted == count
              && step.Dropped == 12 - count && step.DropReason == (count == 12 ? null : "particle_capacity"),
              $"wrong burst for {id}");
    }

    private static void QuietRoutes()
    {
        using var fx = new BadgeFeedback();
        var lost = Finish("LRLRLLRL", 5, 1);
        var won = Finish("LRLRLRRL", 6, 2);
        Paint("loss", fx, lost, 0);
        Paint("win-without-credit", fx, won, 0);
        Check(fx.Receive(fx.Generation, Credit, false) == BadgeReceipt.Denied &&
              fx.Receive(fx.Generation, 0, true) == BadgeReceipt.Invalid, "invalid settlement status");
        Check(fx.Advance(1, 1000).Requested == 0, "rejected settlement emitted");
        Paint("denied", fx, won, 0);
        var seven = Finish("LRLRLRLL", 7, 3);
        fx.Enabled = false;
        Check(fx.Receive(fx.Generation, Credit, true) == BadgeReceipt.Disabled, "disabled");
        Check(fx.Advance(2, 1000).Requested == 0, "disabled settlement emitted");
        Paint("disabled", fx, seven, 0);
        fx.Enabled = true;
        Check(fx.Receive(fx.Generation, Credit, true) == BadgeReceipt.Duplicate, "replayed on enable");
        Check(fx.Receive(fx.Generation, Credit + 1, true) == BadgeReceipt.Queued, "enqueue");
        fx.Enabled = false;
        fx.Enabled = true;
        Check(fx.Advance(3, 1000).Requested == 0, "queued credit survived disabling feedback");
        Paint("reenabled", fx, seven, 0);
    }

    private static void Timeline(Simulation sim)
    {
        using var fx = new BadgeFeedback();
        ulong owner = fx.Generation;
        Check(fx.Receive(owner, Credit, true) == BadgeReceipt.Queued &&
              fx.Receive(owner, Credit, true) == BadgeReceipt.Duplicate, "repeated pending response");
        Check(!fx.Advance(1, 20_000, paused: true).Advanced && !fx.Advance(2, 0).Advanced, "pending on pause");
        Paint("pending", fx, sim, 0);
        var birth = fx.Advance(3, 1000);
        CheckBurst(birth, Credit, 12);
        Check(birth.ClockUs == 1000 && birth.Live == 12, "birth clock");
        foreach (var p in fx.Snapshot.Particles.Span)
            Check(p.X == 712 && p.Y == 171 && p.Age == 0, "badge anchor");
        string first = Paint("birth", fx, sim, 12);
        var saved = fx.Snapshot;
        var receipt = fx.Receive(owner, Credit, true);
        var retry = fx.Advance(3, 125_000);
        Check(receipt == BadgeReceipt.Duplicate && !retry.Advanced && retry.Requested == 0,
              "repeated substep");
        Trace.Add(new { receipt = receipt.ToString(), retry });
        Check(first == Paint("duplicate", fx, sim, 12), "duplicate changed commands");
        Check(fx.Advance(4, 250_000, paused: true).Requested == 0 && ReferenceEquals(saved, fx.Snapshot)
              && first == Paint("pause", fx, sim, 12), "pause changed commands");
        Check(fx.Advance(5, 125_000).ClockUs == 126_000, "sample time");
        var sample = fx.Snapshot;
        foreach (var p in sample.Particles.Span)
            Check(MathF.Abs(p.Age - .125f) < 1e-6f && (p.X != 712 || p.Y != 171), "sample motion");
        var commands = Paint("sample", fx, sim, 12);
        Paint("second", fx, sim, 12, 1280, 800);
        Paint("half", fx, sim, -1, view: BadgeView.Fit(960, 540) with { Left = 712 });
        Check(fx.LastDraw.Clipped is > 0 and < 12, "half-plane did not clip");
        Paint("outside", fx, sim, 0, view: BadgeView.Fit(960, 540) with { Right = 600 });
        Check(fx.LastDraw.Clipped == 12 && fx.LastDraw.BudgetDropped == 0, "full clip");
        Paint("short", fx, sim, 5, budget: 5);
        Check(fx.LastDraw.BudgetDropped == 7 && fx.LastDraw.DropReason == "sprite_budget", "short buffer");
        Check(commands == Paint("retry", fx, sim, 12) && ReferenceEquals(sample, fx.Snapshot), "retry advanced");
        fx.Enabled = false;
        Paint("hidden", fx, sim, 0);
        Check(fx.LastDraw.Hidden == 12, "hidden accounting");
        fx.Enabled = true;
        Check(fx.Advance(6, 250_000).ClockUs == 376_000, "fade time");
        Paint("fade", fx, sim, 12);
        Check(fx.Advance(7, 124_999).Live == 12, "premature retirement");
        Paint("before", fx, sim, -1);
        Check(fx.Advance(8, 1).Live == 0, "500 ms boundary");
        Paint("boundary", fx, sim, 0);
        Check(fx.Advance(9, 1000).ClockUs == 502_000 && fx.Last.Live == 0, "501 ms expiry");
        Paint("expired", fx, sim, 0);
    }

    private static void Recovery(Simulation sim)
    {
        using var fx = new BadgeFeedback(capacity: 5);
        ulong owner = fx.Generation;
        Check(fx.Receive(owner, Credit, true) == BadgeReceipt.Queued, "tight burst");
        CheckBurst(fx.Advance(1, 1000), Credit, 5);
        Paint("tight", fx, sim, 5);
        Check(fx.Receive(owner, Credit + 1, true) == BadgeReceipt.Queued, "second credit");
        CheckBurst(fx.Advance(2, 125_000), Credit + 1, 0);
        Paint("full", fx, sim, 5);
        var prior = fx.Snapshot;
        string old = Hash(prior);
        var emitter = BadgeFeedback.Plan().Emitters[0];
        Reject(() => fx.Reopen(new EffectPlan([emitter], [new(emitter.LocalId, 13)])), EffectStatus.Dependency);
        Reject(() => fx.Reopen(new EffectPlan([emitter], [new(emitter.LocalId, emitter.LocalId)])), EffectStatus.Cycle);
        Check(owner == fx.Generation && Hash(fx.Read(prior.Report)) == old, "bad dependency replaced the player");
        Paint("kept", fx, sim, 5);
        fx.Reopen();
        Check(fx.Generation != owner && fx.Snapshot.Particles.IsEmpty, "reopen retained local state");
        Check(fx.Receive(owner, Credit + 2, true) == BadgeReceipt.Stale &&
              fx.Receive(fx.Generation, Credit, true) == BadgeReceipt.Duplicate, "stale callback");
        Reject(() => fx.Read(prior.Report), EffectStatus.Stale);
        Check(fx.Receive(fx.Generation, Credit + 2, true) == BadgeReceipt.Queued, "repair credit");
        Reject(() => fx.Advance(1, 1_000_001), EffectStatus.Invalid);
        CheckBurst(fx.Advance(1, 1000), Credit + 2, 12);
        fx.Advance(2, 125_000);
        Paint("repaired", fx, sim, 12);
        var original = fx.Snapshot;
        string digest = Hash(original);
        Check(fx.Receive(fx.Generation, Credit + 3, true) == BadgeReceipt.Queued, "queue before replacement");
        fx.Reopen(seed: 43);
        Check(fx.Receive(fx.Generation, Credit + 4, true) == BadgeReceipt.Queued, "seed credit");
        CheckBurst(fx.Advance(1, 1000), Credit + 4, 12);
        fx.Advance(2, 125_000);
        var now = fx.Snapshot.Report;
        Check(now.Generation != original.Report.Generation && now.Tick == original.Report.Tick &&
              now.ClockUs == original.Report.ClockUs && now.Live == original.Report.Live, "generation collision test");
        Reject(() => fx.Read(original.Report), EffectStatus.Stale);
        Check(Hash(original) == digest && Hash(fx.Read(now)) != digest, "seed-only replacement");
        Paint("new-seed", fx, sim, 12);
        using var second = new BadgeFeedback();
        Check(second.Receive(fx.Generation, Credit, true) == BadgeReceipt.Stale &&
              second.Receive(second.Generation, Credit, true) == BadgeReceipt.Queued, "session separation");
        CheckBurst(second.Advance(1, 1000), Credit, 12);
        second.Advance(2, 125_000);
        Check(Hash(second.Snapshot) == digest && now == fx.Snapshot.Report, "independent session");
        Paint("other-session", second, sim, 12);
    }

    private static void Main(string[] args)
    {
        var profile = typeof(PreviewLoader).GetMethods().Any(m => m.Name == "Prepare") ? "preview" : "pack";
        Check(args[0] == profile, "wrong profile");
        QuietRoutes();
        var game = Finish("LRLRLRLR", 8, 3);
        var battle = (game.Elapsed, game.Gems, game.Lives, game.Score, game.PlayerId, game.Won, game.Shield);
        Timeline(game);
        Recovery(game);
        Check(battle == (game.Elapsed, game.Gems, game.Lives, game.Score, game.PlayerId, game.Won, game.Shield),
              "presentation changed the battle");
#if PLAY_FLIGHT
        FlightTrial(args);
#endif
        using var proc = Process.GetCurrentProcess();
        var module = proc.Modules.Cast<ProcessModule>().Single(m =>
            string.Equals(m.ModuleName, "NovaEffects.dll", StringComparison.OrdinalIgnoreCase));
        Check(string.Equals(module.FileName, Path.Combine(AppContext.BaseDirectory, module.ModuleName),
                            StringComparison.OrdinalIgnoreCase), "wrong native DLL");
        Console.WriteLine(JsonSerializer.Serialize(new {
            profile, runtime = RuntimeInformation.FrameworkDescription, module = module.ModuleName,
            managed = typeof(EffectPlayer).Assembly.GetName().Name, trace = Trace
        }));
    }
}
