using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using Desktop;
using Live;
using Nova.Gameplay;
using Nova.Language;

internal static class Flight
{
    internal static void Check(bool value, string label)
    {
        if (!value) throw new InvalidDataException(label);
    }

    internal sealed record Battle(int Step, int Gems, int Lives, bool Shield, bool Won, int Kills, int Score,
                                  List<object> Crossings);

    internal static Battle Play(JsonElement plan)
    {
        var sim = new Simulation();
        var crossings = new List<object>();
        var events = plan.GetProperty("crossings");
        int tick = 0;
        var actions = plan.GetProperty("actions");
        int next = 1; // Simulation starts a fresh run. Only lane choices enter gameplay.
        while (!sim.Won && !sim.Lost)
        {
            Check(tick < 2500, "battle did not finish");
            if (next < actions.GetArrayLength() - 1 && actions[next].GetProperty("step").GetInt32() == tick)
            {
                int lane = actions[next++].GetProperty("action").GetString() switch
                {
                    "L" => 0,
                    "R" => 1,
                    _ => throw new InvalidDataException("unexpected action")
                };
                sim.Select(lane);
            }
            sim.Step(.01f);
            ++tick;
            if (crossings.Count < events.GetArrayLength() &&
                events[crossings.Count].GetProperty("step").GetInt32() == tick)
            {
                var at = events[crossings.Count];
                Check(sim.PlayerX == at.GetProperty("x").GetSingle() &&
                      sim.Gems == at.GetProperty("gems").GetInt32() &&
                      sim.Lives == at.GetProperty("lives").GetInt32() &&
                      sim.Shield == at.GetProperty("shield").GetBoolean(), $"divergence at {tick}");
                crossings.Add(new { step = tick, x = sim.PlayerX, sim.Gems, sim.Lives, sim.Shield });
            }
        }
        var end = plan.GetProperty("result");
        Check(tick == end.GetProperty("step").GetInt32() && next == actions.GetArrayLength() - 1 &&
              crossings.Count == events.GetArrayLength() && sim.Won == end.GetProperty("won").GetBoolean() &&
              sim.Gems == end.GetProperty("gems").GetInt32() && sim.Lives == end.GetProperty("lives").GetInt32() &&
              sim.Shield == end.GetProperty("shield").GetBoolean(), "battle result mismatch");
        return new(tick, sim.Gems, sim.Lives, sim.Shield, sim.Won, sim.Kills, sim.Score, crossings);
    }

    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame Frame(Session session, ulong now, ulong dt, ReadOnlySpan<uint> input,
                                          Span<uint> commands);

    // This is a CPU-only feedback consumer. It has no access to the local ledger.
    internal static object Feedback(bool signal, bool enabled, int delta, bool synthetic = false)
    {
        using var fx = new BadgeFeedback { Enabled = enabled };
        var response = fx.Receive(fx.Generation, 1, signal);
        var step = fx.Advance(1, 16_666);
        Span<uint> commands = stackalloc uint[3 + 10 * GameFrame.MaxSprites];
        commands.Clear();
        commands[0] = 0x4e470002;
        uint[] input = [commands[0], 960, 540, 0, 0, 0, 0, 0, 0];
        var frame = Frame(default, 16_666_000, 16_666_000, input, commands);
        var draw = fx.Draw(ref frame);
        for (int i = 0; i < frame.SpriteCount; ++i)
            Check(commands[3 + 10 * i + 7] == BadgeFeedback.FirstTag + i &&
                  commands[3 + 10 * i + 8] == BadgeFeedback.Spark, "unexpected badge sprite");
        Check(frame.SpriteCount == draw.Submitted && draw.Submitted == (signal && enabled ? 12 : 0),
              "unexpected feedback");
        string result = draw.Submitted != 0 && delta == 0 ? "false_success"
            : delta == 1 && draw.Submitted == 0 ? "credited_without_feedback"
            : delta == 1 ? "credited" : "not_credited";
        Check(synthetic == (result == "false_success"), "feedback disagrees with independent balance");
        string digest = Convert.ToHexStringLower(SHA256.HashData(
            MemoryMarshal.AsBytes(commands[..(3 + 10 * frame.SpriteCount)])));
        return new { synthetic, signal, enabled, response = response.ToString(), step, draw, digest, delta, result };
    }
}
