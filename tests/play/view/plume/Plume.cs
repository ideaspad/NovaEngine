using Nova.Gameplay;

namespace Desktop;

// Cumulative counters belong to one Port. A second view may draw without
// changing any counter, including the emitter's fractional birth cursor.
internal readonly record struct PlumeState(ulong Steps, ulong ElapsedNs, ulong Requested,
    ulong Emitted, ulong Dropped, int Live, int Capacity);

internal sealed partial class Port
{
    private ulong plumeSteps, plumeTimeNs, emitted, dropped;

    internal PlumeState Plume => new(plumeSteps, plumeTimeNs, emitted + dropped,
                                    emitted, dropped, exhaust.Count, exhaust.Capacity);

    private void StepPlume(ulong elapsedNs)
    {
        if (elapsedNs == 0) return;
        ++plumeSteps;
        plumeTimeNs += elapsedNs;
        exhaust.Update(elapsedNs * 1e-9f);
        if (!launched) return; // Cool down in flight order. Do not clear old sparks.
        VfxEmission births = nozzleEmitter.Emit(exhaust, 0, 66, elapsedNs, 92, Flare);
        emitted += (ulong)births.Emitted;
        dropped += births.Dropped;
    }

    internal int DrawPlume(ref GameFrame frame, float scale, float x, float nozzle) =>
        exhaust.Draw(ref frame, 100, exhaust.Capacity, scale, x, nozzle);
}
