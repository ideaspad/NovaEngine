#nullable enable
using System;
using System.Collections.Generic;

namespace Live;

// Same input driver for command-buffer checks and the real presentation host.
// Move describes an input, not the expected result. It never sets game state.
internal static class FlightRoute
{
    internal readonly record struct Move(string Action, int X, int Y, int ElapsedMs)
    {
        internal void WriteInput(Span<uint> input)
        {
            input.Clear();
            input[0] = 0x4e470002;
            input[1] = 960;
            input[2] = 540;
            if (Action == "Wait") return;
            input[4] = 2;
            for (int i = 9; i <= 13; i += 4)
            {
                input[i] = (i == 9 ? 2u : 3u) | 256u | 512u;
                input[i + 1] = 1;
                input[i + 2] = (uint)X;
                input[i + 3] = (uint)Y;
            }
        }
    }

    internal static Move Click(string action) => action switch
    {
        "Launch" or "Return" => new(action, 480, 490, 0),
        "Pause" => new(action, 902, 45, 0),
        "Resume" or "Replay" => new(action, 480, 366, 0),
        "L" => new(action, 336, 446, 0),
        "R" => new(action, 624, 446, 0),
        _ => throw new ArgumentException("Unknown input.", nameof(action))
    };

    internal static Move Wait(int ms) => ms >= 0 ? new("Wait", 0, 0, ms)
        : throw new ArgumentOutOfRangeException(nameof(ms));

    internal static IEnumerable<Move> Play(FlightLoop loop, string route, bool pause = false, int maxTicks = 15)
    {
        bool midpoint = route == "midpoint";
        if (midpoint) route = "LRLRLRLR";
        if (maxTicks is < 1 or > 15 || route.Length != 8 || route.Trim('L', 'R').Length != 0)
            throw new ArgumentException("Expected 8 L/R choices and a frame size of 1-15 ticks.");
        if (loop.ScreenName != "Playing" || loop.Ticks != 0)
            throw new InvalidOperationException("Start a fresh battle before driving it.");
        for (int tick = 0; tick < 2500;)
        {
            if (loop.ScreenName is "Won" or "Lost") yield break;
            if (loop.Ticks != tick || loop.ScreenName != "Playing")
                throw new InvalidOperationException($"Driver lost synchronization at tick {tick}.");
            if (tick < 2400 && tick % 300 == 0) yield return Click(route[tick / 300].ToString());
            if (midpoint && tick == 190) yield return Click("R");
            if (pause && tick == 250)
            {
                yield return Click("Pause") with { ElapsedMs = 25 };
                yield return Wait(1000);
                yield return Click("Resume") with { ElapsedMs = 25 };
            }
            // Expose each collision boundary and exact 20-tick lane arrival.
            int next = Math.Min(tick + maxTicks, 2500);
            int phase = tick % 300;
            int offset = phase < 20 ? 20 : phase < 200 ? 200 : 300;
            next = Math.Min(next, tick - phase + offset);
            if (midpoint && tick < 190) next = Math.Min(next, 190);
            if (pause && tick < 250) next = Math.Min(next, 250);
            yield return Wait(10 * (next - tick));
            tick = next;
        }
    }
}
