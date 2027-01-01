using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;
using Nova.Gameplay;
using static Live.FlightRoute;

namespace Live;

internal static partial class Probe
{
    // Exercise the real scene transitions and the same input/command route as
    // the display host. Only the settlement responses are scripted here.
    private static void FlightTrial(string[] args)
    {
        using var log = new StreamWriter(args[1]);
#if NOVA_PACK_ONLY
        using var loop = new FlightLoop("content", args[2], args[3]);
#else
        using var loop = new FlightLoop("content");
#endif
        using var fx = new BadgeFeedback();
        ulong time = 0, substep = 0, retired = 0;
        int outcomes = 0, overlays = 0, bursts = 0, frames = 0;
        var moves = new List<string>();
        string settlement = "immediate";
        var samples = new List<object>();
        var receipts = new List<object>();

        void Respond(ulong owner, ulong serial, bool credited, BadgeReceipt expected)
        {
            var result = fx.Receive(owner, serial, credited);
            Check(result == expected, $"receipt {serial}: expected {expected}, got {result}");
            receipts.Add(new { owner, serial = serial.ToString(), credited, result = result.ToString() });
        }

        loop.Outcome = won =>
        {
            ++outcomes;
            Check(won == (settlement != "lost"), "wrong outcome callback");
            if (settlement == "immediate")
                Respond(fx.Generation, Credit, true, BadgeReceipt.Queued);
            else if (settlement == "declined")
                Respond(fx.Generation, Credit + 1, false, BadgeReceipt.Denied);
            fx.Advance(++substep, 1000);
        };
        loop.Overlay = (ref GameFrame frame) =>
        {
            ++overlays;
            if (loop.ScreenName == "Won") fx.Overlay(ref frame);
        };

        int Step(Move move)
        {
            var previous = loop.ScreenName;
            bool terminal = previous is "Won" or "Lost";
            if (terminal && move.Action == "Wait")
                fx.Advance(++substep, checked((uint)move.ElapsedMs * 1000));
            Span<uint> input = stackalloc uint[17];
            Span<uint> words = stackalloc uint[3 + GameFrame.MaxSprites * 10];
            Span<uint> again = stackalloc uint[3 + GameFrame.MaxSprites * 10];
            move.WriteInput(input);
            words.Clear();
            again.Clear();
            words[0] = again[0] = 0x4e470002;
            ulong dt = (ulong)move.ElapsedMs * 1_000_000;
            var frame = FlightLoop.Borrow(default, time += dt, dt, input, words);
            ++frames;
            var state = loop.Step(ref frame);
            var snapshot = fx.Snapshot;
            var redraw = FlightLoop.Borrow(default, time, dt, input, again);
            Check(ReferenceEquals(loop.Redraw(ref redraw), state) && words.SequenceEqual(again)
                  && ReferenceEquals(fx.Snapshot, snapshot) && overlays == frames, "redraw re-entered the game");
            loop.FrameAccepted();
            if (terminal && loop.ScreenName != previous)
            {
                retired = fx.Generation;
                fx.Reopen();
                substep = 0;
            }
            int stars = 0;
            for (int i = 0; i < frame.SpriteCount; ++i)
                if (words[3 + 10 * i + 7] is >= 3500 and < 3550)
                {
                    Check(words[3 + 10 * i + 8] == 5 && loop.ScreenName == "Won", "misplaced star");
                    ++stars;
                }
            Check(stars == (loop.ScreenName == "Won" ? fx.LastDraw.Submitted : 0), "unaccounted star");
            string hash = Hash<uint>(words[..(3 + frame.SpriteCount * 10)]);
            if (move.Action != "Wait") moves.Add(move.Action);
            if (loop.ScreenName is "Won" or "Lost")
            {
                Check(loop.Ticks == 2500, "presentation advanced a terminal battle");
                if (fx.Last.Requested > 0) ++bursts;
                samples.Add(new { frames, settlement, stars, loop.Gems, hash, fx.Last, fx.LastDraw });
            }
            log.WriteLine(JsonSerializer.Serialize(new {
                frames, time, move, state, accepted = loop.Accepted, settlement, outcomes, receipts, stars,
                fx.Last, fx.LastDraw, hash, particles = Hash(fx.Snapshot)
            }));
            receipts.Clear();
            return stars;
        }

        void Fly(string action, string route, int gems)
        {
            Step(Click(action));
            foreach (var move in Play(loop, route, pause: true)) Step(move);
            Check(loop.Gems == gems && loop.Ticks == 2500, $"inputs {route}");
        }

        Step(Wait(0));
        Fly("Launch", "LRLRLRLR", 8);
        CheckBurst(fx.Last, Credit, 12);
        Respond(fx.Generation, Credit, true, BadgeReceipt.Duplicate);
        Check(Step(Wait(0)) == 12 && Step(Wait(125)) == 12 && Step(Wait(250)) == 12 &&
              Step(Wait(125)) == 0 && Step(Wait(1)) == 0, "live lifetime");
        settlement = "declined";
        Fly("Replay", "LRLRLRRL", 6);
        Check(Step(Wait(125)) == 0, "declined settlement emitted");
        settlement = "delayed";
        Fly("Replay", "LRLRLRLL", 7);
        Check(Step(Wait(125)) == 0, "emitted before delayed receipt");
        Respond(retired, Credit + 2, true, BadgeReceipt.Stale);
        Respond(fx.Generation, Credit + 2, true, BadgeReceipt.Queued);
        Check(Step(Wait(1)) == 12, "delayed settlement");
        Check(Step(Click("Return")) == 0 && loop.ScreenName == "Hangar" && fx.Snapshot.Particles.IsEmpty,
              "return retained prior session");
        Respond(retired, Credit + 3, true, BadgeReceipt.Stale);
        settlement = "lost";
        Fly("Launch", "LRLRLLRL", 5);
        Check(Step(Wait(125)) == 0 && Step(Click("Return")) == 0 && loop.ScreenName == "Hangar" &&
              outcomes == 4 && bursts == 2 && frames == overlays, "outcome isolation");
        Trace.Add(new { flight = new { frames, outcomes, bursts, overlays, moves, samples } });
    }
}
