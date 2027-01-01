using System;
using System.Diagnostics;
using System.Runtime;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using Desktop;
using Nova.Gameplay;

// CPU harness in the same assembly as the local ABI fixture. No renderer,
// host or native session. The game writes the real command buffer.
internal sealed class Run
{
    private readonly Board game = new();
    private readonly uint[] input = new uint[9 + 64 * 4];
    private readonly uint[] words = new uint[GameFrame.HeaderWords + GameFrame.MaxSprites * GameFrame.SpriteWords];
    private ulong now;

    private void Frame(ulong dt, uint x = 0, uint y = 0, bool down = false)
    {
        now += dt;
        input[1] = 960;
        input[2] = 540;
        input[4] = x == 0 ? 0u : 1u;
        input[7] = down ? 2u : 0;
        input[9] = 256 + (uint)(down ? EdgeKind.Capture : EdgeKind.Uncapture);
        input[10] = 1;
        input[11] = x;
        input[12] = y;
        words[2] = 0;
        GameFrame frame = new(default, now, dt, input, words);
        game.Update(ref frame);
    }

    private void Title()
    {
        Frame(0);
        for (int n = 0; n < 4; n++) Frame(16_000_000);
        Frame(12_445_000, 480, 366, true);
    }

    private ReadOnlySpan<byte> Output => MemoryMarshal.AsBytes(
        words.AsSpan(0, checked(GameFrame.HeaderWords + (int)words[2] * GameFrame.SpriteWords)));

    private bool Has(uint tag, uint texture)
    {
        for (int i = 0; i < words[2]; ++i)
        {
            int p = GameFrame.HeaderWords + i * GameFrame.SpriteWords;
            if (words[p + 7] == tag && words[p + 8] == texture) return true;
        }
        return false;
    }

    private static void Check(bool ok, string reason)
    {
        if (!ok) throw new InvalidOperationException(reason);
    }

    private static void Main()
    {
        // The module initializer, if present, runs before Main. Report its
        // cost as part of the separate process-to-ready measurement.
        var run = new Run();
        run.Title();
        Console.WriteLine("ready");
        long beforeJit = JitInfo.GetCompilationTime(true).Ticks;
        long beforeMethods = JitInfo.GetCompiledMethodCount(true);
        long before = Stopwatch.GetTimestamp();
        run.Frame(2_635_700, 480, 366);
        long launch = Stopwatch.GetTimestamp();
        long methods = JitInfo.GetCompiledMethodCount(true) - beforeMethods;
        long jit = JitInfo.GetCompilationTime(true).Ticks - beforeJit;
        Check(run.words[2] == 55 && run.Has(2000, 1), "unexpected opening flight");

        using var sequence = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
        sequence.AppendData(run.Output);
        // Preserve the recorded 358.14 ms stall and compare with the original
        // 150 ms clamp on another instance. Do not synthesize catch-up ticks.
        run.Frame(358_140_400);
        var normal = new Run();
        normal.Title();
        normal.Frame(2_635_700, 480, 366);
        normal.Frame(150_000_000);
        Check(run.Output.SequenceEqual(normal.Output), "launch elapsed clamp changed");
        sequence.AppendData(run.Output);

        for (int tick = 16; tick <= 2500; tick++)
        {
            int wave = (tick - 16) / 300;
            int phase = (tick - 16) % 300;
            if (wave < 8 && phase <= 1)
                run.Frame(10_000_000, wave % 2 == 0 ? 336u : 624u, 446, phase == 0);
            else run.Frame(10_000_000);
            sequence.AppendData(run.Output);
        }
        Check(run.Has(3001, 9) && run.Has(3016, 5) && run.Has(3017, 5), "expected eight-gem win");
        Console.WriteLine(JsonSerializer.Serialize(new
        {
            launchNs = Stopwatch.GetElapsedTime(before, launch).Ticks * 100,
            launchJitNs = jit * 100,
            launchMethods = methods,
            commands = Convert.ToHexStringLower(sequence.GetHashAndReset())
        }));
    }
}
