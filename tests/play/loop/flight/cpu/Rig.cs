#nullable enable
using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using Desktop;
using Nova.Gameplay;
using static Live.FlightRoute;

namespace Live;

// No GPU or OS input. FrameAccepted belongs to this CPU consumer only.
internal sealed class Rig : IDisposable
{
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    private readonly uint[] output = new uint[3 + GameFrame.MaxSprites * 10];
    private readonly uint[] replay = new uint[3 + GameFrame.MaxSprites * 10];
    private readonly uint[] original = new uint[3 + GameFrame.MaxSprites * 10];
    private readonly TextWriter? trace;
    private readonly string name;
    private readonly string revision;
    private Board? board;
    private ulong time;
    internal readonly FlightLoop Game;
    internal object State = null!;
    internal int Comparisons { get; private set; }
    internal int Peak { get; private set; }
    internal int Count => (int)output[2];
    internal ReadOnlySpan<uint> Words => output.AsSpan(0, 3 + 10 * Count);

    internal static void Check(bool ok, string message)
    {
        if (!ok) throw new InvalidDataException(message);
    }

    internal Rig(string cases, string stage, string label, TextWriter? log)
    {
        name = label;
        trace = log;
        var spec = JsonElement.Parse(File.ReadAllBytes(Path.Combine(cases, "result.json")))
                              .GetProperty("cases").GetProperty(stage);
#if NOVA_PACK_ONLY
        revision = spec.GetProperty("contentRevision").GetString()!;
        string id = Convert.ToHexStringLower(SHA256.HashData(
            File.ReadAllBytes(Path.Combine(AppContext.BaseDirectory, "Game.Factory.dll"))));
        Game = new(Path.Combine(cases, "player", stage), revision, id);
#else
        revision = spec.GetProperty("sourceRevision").GetString()!;
        Game = new(Path.Combine(cases, "sources", stage));
#endif
        Step(Wait(0));
        Check(Game.ScreenName == "Hangar" && JsonSerializer.SerializeToElement(State)
            .GetProperty("revision").GetString() == revision, "unexpected initial scene or revision");
    }

    private static GameFrame Frame(Move move, ulong time, Span<uint> input, uint[] rows)
    {
        move.WriteInput(input);
        rows[0] = input[0];
        rows[1] = rows[2] = 0;
        return FlightLoop.Borrow(default, time, checked((ulong)move.ElapsedMs * 1_000_000), input, rows);
    }

    internal void ClickAt(string key) => Step(Click(key));

    internal void Step(Move move, FlightLoop.Stamp? old = null, bool accept = true)
    {
        Span<uint> input = stackalloc uint[17];
        time += checked((ulong)move.ElapsedMs * 1_000_000);
        var frame = Frame(move, time, input, output);
        State = old == null ? Game.Step(ref frame) : Game.Step(ref frame, old);
        Check(Count is > 0 and <= 128, "invalid command count");
        Peak = Math.Max(Peak, Count);

        int updates = Game.Advances;
        ulong ended = Game.Ended;
        var extra = Frame(Click("R") with { ElapsedMs = 800 }, time + 800_000_000, input, replay);
        var echoed = Game.Redraw(ref extra);
        Check(ReferenceEquals(echoed, State) && Game.Ended == ended && Game.Advances == updates &&
              Words.SequenceEqual(replay.AsSpan(0, Words.Length)), "extra viewport mutated the frame");
        if (accept) Game.FrameAccepted();
        if (trace != null)
        {
            var digest = Convert.ToHexStringLower(SHA256.HashData(MemoryMarshal.AsBytes(Words)));
            trace.WriteLine(JsonSerializer.Serialize(new
            {
                name, timeNs = time, move, old, accept, state = State, digest
            }, Json));
        }

        if (move.Action == "Launch" && Game.ScreenName == "Playing")
        {
            board = new Board();
            move = new("Launch", 480, 366, 0); // original title button
        }
        if (board == null) return;
        if (Game.ScreenName == "Hangar") { board = null; return; }
        var legacy = Frame(move, time, input, original);
        board.Update(ref legacy);
        int added = Game.ScreenName is "Won" or "Lost" ? 9 : 0;
        Check(Count - added == legacy.SpriteCount, $"{name}: legacy count at {Game.Ticks}");
        int length = 10 * legacy.SpriteCount;
        Check(Words[3..(3 + length)].SequenceEqual(original.AsSpan(3, length)),
              $"{name}: legacy command divergence at {Game.Ticks}");
        ++Comparisons;
    }

    internal void StopComparing() => board = null;
    public void Dispose() => Game.Dispose();
}
