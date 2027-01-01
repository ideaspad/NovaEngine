using System;
using System.IO;
using System.Text.Json;
using Nova.Effects;

// Arguments: original generation, original seed, replacement seed.
ulong generation = ulong.Parse(args[0]);
uint oldSeed = uint.Parse(args[1]), newSeed = uint.Parse(args[2]);
if (generation is 0 or ulong.MaxValue || oldSeed == newSeed) throw new ArgumentException();

static EffectPlan Plan(uint seed) => new(
    [new EffectEmitter(9007199254740992, 0xc300000000000012, 7, 12, 500, 48, seed)], []);

static EffectReport Sample(EffectPlayer player)
{
    player.Step(1, 0, paused: true);
    player.Step(2, 1_000, 1, 40, 20);
    return player.Step(3, 125_000);
}

static void Check(bool ok, string name)
{
    if (!ok) throw new InvalidDataException(name);
}

static string Attempt(Func<EffectSnapshot> read, out EffectSnapshot? snapshot)
{
    snapshot = null;
    try { snapshot = read(); return "Accepted"; }
    catch (EffectException e) { return e.Status.ToString(); }
    catch (ObjectDisposedException) { return "Disposed"; }
}

static bool SameParticles(EffectSnapshot? a, EffectSnapshot b) =>
    a is not null && a.Particles.Span.SequenceEqual(b.Particles.Span);

var original = new EffectPlayer(Plan(oldSeed), generation);
var old = Sample(original);
var saved = original.Read(old);
var frozen = saved.Particles.ToArray();
original.Dispose();
var disposed = Attempt(() => original.Read(old), out _);

// Deliberately violate the native replacement rule only for this player.
using var reused = new EffectPlayer(Plan(newSeed), generation);
var current = Sample(reused);
var expected = reused.Read(current);
var collision = Attempt(() => reused.Read(old), out var misbound);
var rows = new EffectParticle[12];
reused.Read(old, new EffectState[1], rows);
var sameArray = expected.Particles.Span.SequenceEqual(rows);
reused.Step(4, 0, paused: true);
var differentTick = Attempt(() => reused.Read(old), out _);

// Identical workload, now satisfy the replacement rule.
using var fresh = new EffectPlayer(Plan(newSeed), generation + 1);
var replacement = Sample(fresh);
var changedGeneration = Attempt(() => fresh.Read(old), out _);
var recovery = fresh.Read(replacement);
var unchanged = saved.Particles.Span.SequenceEqual(frozen);
Console.WriteLine(JsonSerializer.Serialize(new {
    oldSeed, newSeed, old, current, replacement, disposed, collision, differentTick, changedGeneration,
    oldFirst = frozen[0], newFirst = expected.Particles.Span[0], readFirst = misbound?.Particles.Span[0],
    sameArray, matchesReplacement = SameParticles(misbound, expected),
    matchesOld = SameParticles(misbound, saved), recovery = SameParticles(recovery, expected), unchanged
}));
Check(old == new EffectReport(generation, 3, 126_000, 12, false) && old == current, "report equality");
Check(collision == "Accepted" && SameParticles(misbound, expected) &&
      !SameParticles(misbound, saved) && sameArray, "wrong owner reproduction");
Check(changedGeneration == "Stale" && differentTick == "Stale" && disposed == "Disposed", "controls");
Check(SameParticles(recovery, expected) && unchanged, "recovery and detached snapshot");
