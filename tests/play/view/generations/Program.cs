using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using System.Threading.Tasks;
using Nova.Effects;

// Keep the E4 workload and compare particle bytes before and after a seed-only replacement.
const ulong Star = 9007199254740992;
static EffectPlan Plan(uint seed) => new([new EffectEmitter(Star, 0xc300000000000012, 7, 12, 500, 48, seed)], []);

static void Check(bool success, string reason)
{
    if (!success) throw new InvalidDataException(reason);
}

static string Digest(EffectSnapshot snapshot) =>
    Convert.ToHexStringLower(SHA256.HashData(MemoryMarshal.AsBytes(snapshot.Particles.Span)));

static string Reject(EffectStatus status, Action action)
{
    try { action(); }
    catch (EffectException ex) when (ex.Status == status) { return ex.Status.ToString(); }
    throw new InvalidDataException($"Expected {status}");
}

static object Stale(EffectPlayer player, EffectReport report)
{
    var untouched = new EffectState(99, 1, 2, 3, 4);
    EffectState[] states = [untouched];
    var particles = new EffectParticle[12];
    var snapshot = Reject(EffectStatus.Stale, () => player.Read(report));
    var buffered = Reject(EffectStatus.Stale, () => player.Read(report, states, particles));
    Check(states[0] == untouched && particles.All(p => p == default), "stale report wrote caller memory");
    return new { snapshot, buffered };
}

static EffectSnapshot Sample(EffectPlayer player)
{
    player.Step(1, 0, paused: true);
    var first = player.Step(2, 1_000, 1, 40, 20);
    Check(player.Read(first).States.Span[0] == new EffectState(Star, 12, 12, 0, 12), "first emission");
    var report = player.Step(3, 125_000);
    Check(report == new EffectReport(player.Generation, 3, 126_000, 12, false), "E4 timeline");
    var a = player.Read(report);
    var states = new EffectState[1];
    var particles = new EffectParticle[12];
    player.Read(report, states, particles);
    Check(states[0] == new EffectState(Star, 0, 0, 0, 12) && a.States.Span.SequenceEqual(states)
          && a.Particles.Span.SequenceEqual(particles), "second viewport");
    Reject(EffectStatus.Stale, () => player.Step(report.Tick, 1_000, 2));
    Reject(EffectStatus.Capacity, () => player.Read(report, states, new EffectParticle[11]));
    Check(Digest(player.Read(report)) == Digest(a), "redraw or rejected read advanced the clock");
    return a;
}

static object Replace(bool explicitId)
{
    EffectPlayer Create(uint seed) => explicitId ? new EffectPlayer(Plan(seed), 17) : new EffectPlayer(Plan(seed));
    using var original = Create(42);
    var saved = Sample(original);
    var old = saved.Report;
    string oldDigest = Digest(saved);
    original.Dispose();
    try { original.Read(old); throw new InvalidDataException("disposed player accepted report"); }
    catch (ObjectDisposedException) { }

    using var next = Create(43);
    var beforeStep = Stale(next, old);
    var sample = Sample(next);
    var current = sample.Report;
    string newDigest = Digest(sample);
    Check(oldDigest != newDigest && old.Generation != 0 && current.Generation != 0, "missing replacement");
    Check((old.Generation == current.Generation) == explicitId && (old == current) == explicitId, "generation");
    if (explicitId) Check(old.Generation == 17, "explicit generation changed");
    var collision = Stale(next, old);

    // The five public values keep their original comparison and JSON semantics, without
    // letting an independently constructed report access a simulation.
    var recorded = JsonSerializer.Deserialize<EffectReport>(JsonSerializer.Serialize(current));
    Check(recorded == current && recorded.GetHashCode() == current.GetHashCode(), "timeline comparison");
    var deserialized = Stale(next, recorded);
    var rebuilt = Stale(next, new EffectReport(current.Generation, 3, 126_000, 12, false));
    Reject(EffectStatus.Invalid, () => next.Step(4, 1, paused: true));
    Check(Digest(next.Read(current)) == newDigest, "failed input invalidated the active report");
    var paused = next.Step(4, 0, paused: true);
    Check(paused == (current with { Tick = 4 }) && Digest(next.Read(paused)) == newDigest, "paused redraw");
    var priorTick = Stale(next, current);
    var editedTick = Stale(next, current with { Tick = 4 });
    var duplicate = next.Step(5, 1_000, 1);
    Check(duplicate.Duplicate && duplicate.Live == 12 && duplicate.ClockUs == 127_000
          && next.Read(duplicate).States.Span[0].Requested == 0, "duplicate burst");
    var expired = next.Step(6, 375_000);
    Check(expired.Live == 0 && next.Read(expired).Particles.IsEmpty, "501 ms lifetime");
    Check(Digest(saved) == oldDigest && Digest(sample) == newDigest, "detached snapshot changed");
    return new { explicitId, old, current, beforeStep, collision, deserialized, rebuilt, priorTick, editedTick,
        oldDigest, newDigest, oldFirst = saved.Particles.Span[0],
        newFirst = sample.Particles.Span[0], paused, duplicate, expired };
}

static object Migrate()
{
    // An external scheduler can choose the same number as the next automatic owner.
    // Even when both timelines stay live through a frame boundary they cannot cross-read.
    using var legacy = new EffectPlayer(Plan(42), 2);
    var before = Sample(legacy);
    using var replacement = new EffectPlayer(Plan(43));
    var after = Sample(replacement);
    var forward = Stale(replacement, before.Report);
    var reverse = Stale(legacy, after.Report);
    var invalid = new EffectPlan(Plan(43).Emitters.ToArray(), [new EffectDependency(Star, Star)]);
    var rejected = Reject(EffectStatus.Cycle, () => { using var candidate = new EffectPlayer(invalid); });
    Check(Digest(legacy.Read(before.Report)) == Digest(before) &&
          Digest(replacement.Read(after.Report)) == Digest(after), "failed candidate changed active state");
    return new { manual = before.Report, automatic = after.Report, forward, reverse, rejected };
}

var migration = Migrate();
var reused = Replace(true);
var automatic = Replace(false);
var ids = new ulong[32];
Parallel.For(0, ids.Length, new ParallelOptions { MaxDegreeOfParallelism = 4 }, i =>
{
    using var player = new EffectPlayer(Plan(42));
    ids[i] = player.Generation;
});
Check(!ids.Contains(0UL) && ids.Distinct().Count() == ids.Length, "duplicate concurrent generation");
using var process = Process.GetCurrentProcess();
var native = process.Modules.Cast<ProcessModule>().Single(m =>
    string.Equals(m.ModuleName, "NovaEffects.dll", StringComparison.OrdinalIgnoreCase));
Check(string.Equals(native.FileName, Path.Combine(AppContext.BaseDirectory, "NovaEffects.dll"),
                    StringComparison.OrdinalIgnoreCase), "unexpected native module");
Console.WriteLine(JsonSerializer.Serialize(new { migration, reused, automatic, uniqueConcurrent = ids.Length,
    managed = typeof(EffectPlayer).Assembly.Location, native = native.FileName, runtime = Environment.Version.ToString() }));
