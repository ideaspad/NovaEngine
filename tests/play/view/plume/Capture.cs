using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using Nova.Gameplay;
using Nova.Language;

namespace Desktop;

// Only the CPU harness can inject a small pool. Leave the normal game's
// initializer in charge of the shipping capacity.
internal sealed partial class Port
{
    internal Port() { }
    internal Port(int capacity) => exhaust = new VfxPool(capacity);
}

internal record Input(string session, string name, uint width, uint height, ulong dtNs,
                      ulong pauseNs, int tapX, int tapY, int capacity, int viewBudget);

internal sealed class Capture(int capacity)
{
    private readonly Port game = capacity == 48 ? new Port() : new Port(capacity);
    private readonly Original.Port baseline = new();
    private ulong clock;

    // Same test-only frame transport as S2's desktop host. All gameplay,
    // pointer routing and VFX use the installed Nova.Language.dll.
    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame NewFrame(Session session, ulong now, ulong elapsed,
                                             ReadOnlySpan<uint> input, Span<uint> commands);

    private uint[] Record(Game2D target, Input input)
    {
        Span<uint> events = stackalloc uint[9 + 64 * 4];
        events.Clear();
        events[0] = 0x4e470002;
        events[1] = input.width;
        events[2] = input.height;
        if (input.tapX >= 0)
        {
            events[4] = 2;
            for (int i = 0; i < 2; ++i)
            {
                int j = 9 + i * 4;
                events[j] = 256 | (i == 0 ? (uint)EdgeKind.Capture : (uint)EdgeKind.Uncapture);
                events[j + 1] = 1;
                events[j + 2] = (uint)input.tapX;
                events[j + 3] = (uint)input.tapY;
            }
        }
        Span<uint> commands = stackalloc uint[3 + GameFrame.MaxSprites * 10];
        commands.Clear();
        commands[0] = events[0];
        var frame = NewFrame(default, clock, input.dtNs, events, commands);
        if (input.viewBudget < 0)
        {
            target.Update(ref frame);
            if (frame.ContentVersion != 0) throw new InvalidDataException(input.name);
            return commands.Slice(3, frame.SpriteCount * 10).ToArray();
        }

        // Occupy slots as a second view with other content would. Read back
        // only the new transient rows and leave the owning simulation alone.
        int occupied = GameFrame.MaxSprites - input.viewBudget;
        for (int i = 0; i < occupied; ++i) frame.Draw(1, 0, 0, 1, 1);
        float scale = MathF.Min(input.width / 1080f, input.height / 1800f);
        int submitted = game.DrawPlume(ref frame, scale, input.width / 2f, input.height / 2f);
        if (frame.SpriteCount - occupied != submitted) throw new InvalidDataException(input.name);
        return commands.Slice(3 + occupied * 10, submitted * 10).ToArray();
    }

    private void Frame(Input input)
    {
        if (capacity != input.capacity) throw new InvalidDataException(input.session);
        clock = checked(clock + input.pauseNs + input.dtNs);
        uint[] rows = Record(game, input);
        string? original = null;
        if (input.viewBudget < 0 && capacity == 48)
        {
            uint[] other = Record(baseline, input);
            original = Convert.ToHexStringLower(SHA256.HashData(MemoryMarshal.AsBytes(other.AsSpan())));
            if (!rows.AsSpan().SequenceEqual(other))
            {
                Console.WriteLine(JsonSerializer.Serialize(new { input, rows, other }));
                throw new InvalidDataException($"first command divergence: {input.session}/{input.name}");
            }
        }
        Console.WriteLine(JsonSerializer.Serialize(new { input, rows, original, plume = game.Plume }));
    }

    public static void Main()
    {
        if (!BitConverter.IsLittleEndian) throw new PlatformNotSupportedException();
        Dictionary<string, Capture> sessions = [];
        foreach (var input in JsonSerializer.Deserialize<Input[]>(Console.OpenStandardInput())!)
        {
            if (!sessions.TryGetValue(input.session, out var instance))
                sessions.Add(input.session, instance = new Capture(input.capacity));
            instance.Frame(input);
        }
    }
}
