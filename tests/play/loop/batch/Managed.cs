using System;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using Nova.Gameplay;

internal static class Managed
{
    private const int Frames = 240;
    private const int Words = 1 + 128 * 10;
    private const float Step = 1f / 60;

    [DllImport("Bridge", EntryPoint = "NovaSubmit", CallingConvention = CallingConvention.Cdecl)]
    private static extern unsafe uint Submit(uint* source, uint words, uint* target, uint capacity,
                                             ulong* counters, uint slots);

    private sealed class Motion : Behaviour
    {
        internal int Offset;
        internal uint[]? Pending;
        private uint color, tag, slot, id;
        private bool ready;

        protected override void Update(float dt)
        {
            if (Pending is not uint[] packet) return;
            if (dt != Step || ready) throw new InvalidDataException("out of step");
            ReadOnlySpan<uint> row = packet.AsSpan(Offset, 10);
            ReadOnlySpan<float> m = MemoryMarshal.Cast<uint, float>(row[..6]);
            Transform.LocalMatrix = new Affine2D(m[0], m[1], m[2], m[3], m[4], m[5]);
            color = row[6];
            tag = row[7];
            slot = row[8];
            id = row[9];
            Pending = null;
            ready = true;
        }

        internal void Emit(Span<uint> row)
        {
            if (!IsAlive || !ready || Pending != null) throw new InvalidDataException("missing motion");
            Affine2D m = Transform.WorldMatrix;
            Span<float> target = MemoryMarshal.Cast<uint, float>(row[..6]);
            target[0] = m.M00;
            target[1] = m.M01;
            target[2] = m.X;
            target[3] = m.M10;
            target[4] = m.M11;
            target[5] = m.Y;
            row[6] = color;
            row[7] = tag;
            row[8] = slot;
            row[9] = id;
            ready = false;
        }
    }

    private sealed class Sample
    {
        internal readonly uint[] Output = new uint[Words];
        internal readonly ulong[] Receipt = new ulong[4];
        internal long Start, Elapsed, Allocated, Pause;
        internal int Collections, Entities;
    }

    private static long Now()
    {
        long ticks = Stopwatch.GetTimestamp(), hz = Stopwatch.Frequency;
        return (ticks / hz) * 1_000_000_000 + (ticks % hz) * 1_000_000_000 / hz;
    }

    private static int Collections() => GC.CollectionCount(0) + GC.CollectionCount(1) + GC.CollectionCount(2);

    private static unsafe void RejectAndRecover(uint[] packet)
    {
        var output = new uint[Words];
        var receipt = new ulong[4];
        uint length = (uint)packet.Length;
        uint slot = packet[^2];
        Array.Fill(output, uint.MaxValue);
        fixed (uint* p = packet, q = output)
        fixed (ulong* r = receipt)
        {
            packet[^2] = 16;
            uint invalid = Submit(p, length, q, Words, r, 4);
            packet[^2] = slot;
            if (invalid != 2 || Submit(p, length, q, length - 1, r, 4) != 1 ||
                output.AsSpan().ContainsAnyExcept(uint.MaxValue) || receipt.AsSpan().ContainsAnyExcept(0UL))
                throw new InvalidDataException("partial publish on rejected batch");
            if (Submit(p, length, q, Words, r, 4) != 0 || !packet.AsSpan().SequenceEqual(output.AsSpan(0, packet.Length)) ||
                receipt[0] != 1 || receipt[1] != packet[0] || receipt[2] != 4 * length)
                throw new InvalidDataException("batch recovery");
        }
    }

    private static unsafe void Evaluate(uint[][] inputs, Sample[] samples, int peak, int stride)
    {
        using var world = new World();
        var actors = new Motion[(peak + stride - 1) / stride];
        for (int i = 0; i < actors.Length; ++i)
        {
            var actor = world.Create("sprite", obj => obj.AddComponent<Motion>());
            actors[i] = actor.GetRequiredComponent<Motion>();
            actors[i].Offset = 1 + i * stride * 10;
        }
        var commands = new uint[Words];
        for (int frame = 0; frame < Frames; ++frame)
        {
            uint[] source = inputs[frame];
            Sample sample = samples[frame];
            long allocated = GC.GetAllocatedBytesForCurrentThread(), pause = GC.GetTotalPauseDuration().Ticks;
            int collections = Collections();
            sample.Start = Now();
            int count = (int)source[0];
            for (int i = 0; i < count; i += stride) actors[i / stride].Pending = source;
            world.Advance(Step);
            commands[0] = (uint)count;
            for (int i = 0; i < count; ++i)
            {
                int offset = 1 + i * 10;
                Span<uint> target = commands.AsSpan(offset, 10);
                if (i % stride == 0)
                {
                    actors[i / stride].Emit(target);
                    ++sample.Entities;
                }
                else source.AsSpan(offset, 10).CopyTo(target);
            }
            world.EndFrame();
            if (world.Count != actors.Length) throw new InvalidDataException("unexpected pool size");
            fixed (uint* p = commands, q = sample.Output)
            fixed (ulong* r = sample.Receipt)
            {
                if (Submit(p, (uint)source.Length, q, Words, r, 4) != 0)
                    throw new InvalidDataException($"rejected frame {frame + 1}");
            }
            sample.Elapsed = Now() - sample.Start;
            sample.Collections = Collections() - collections;
            sample.Pause = (GC.GetTotalPauseDuration().Ticks - pause) * 100;
            sample.Allocated = GC.GetAllocatedBytesForCurrentThread() - allocated;
        }
    }

    private static void Write(string folder, Sample[] samples)
    {
        if (Directory.Exists(folder)) throw new IOException("fresh output required");
        Directory.CreateDirectory(folder);
        using var binary = new BinaryWriter(new FileStream(Path.Combine(folder, "frames.bin"), FileMode.CreateNew));
        using var stats = new StreamWriter(new FileStream(Path.Combine(folder, "stats.csv"), FileMode.CreateNew));
        stats.WriteLine("frame,sprites,canonicalDigest,crossings,converted,copiedBytes,managedAllocBytes,nativeAllocBytes," +
                        "nativeAllocCount,startNs,elapsedNs,gcPauseNs,gcCollections,entities");
        for (int i = 0; i < Frames; ++i)
        {
            Sample s = samples[i];
            ulong[] r = s.Receipt;
            uint count = s.Output[0];
            if (r[0] != 1 || r[1] != count || r[2] != 4 + 40 * count)
                throw new InvalidDataException($"invalid receipt on frame {i + 1}");
            foreach (uint word in s.Output.AsSpan(0, 1 + (int)count * 10)) binary.Write(word);
            stats.WriteLine($"{i + 1},{count},{r[3]:x16},{r[0]},{r[1]},{r[2]},{s.Allocated},0,0," +
                            $"{s.Start},{s.Elapsed},{s.Pause},{s.Collections},{s.Entities}");
        }
    }

    public static int Main(string[] args)
    {
        CultureInfo.CurrentCulture = CultureInfo.InvariantCulture;
        if (args.Length != 6 || args[0] != "--mode" || args[1] is not ("managed" or "mixed") ||
            args[2] != "--frames" || args[4] != "--out") return 2;
        try
        {
            var inputs = new uint[Frames][];
            var samples = new Sample[Frames];
            int peak = 0;
            using (var input = new BinaryReader(File.OpenRead(args[3])))
            {
                for (int i = 0; i < Frames; ++i)
                {
                    uint count = input.ReadUInt32();
                    if (count is < 1 or > 128) throw new InvalidDataException($"invalid count on frame {i + 1}");
                    inputs[i] = new uint[1 + 10 * count];
                    inputs[i][0] = count;
                    for (int j = 1; j < inputs[i].Length; ++j) inputs[i][j] = input.ReadUInt32();
                    peak = Math.Max(peak, (int)count);
                    samples[i] = new Sample();
                }
                if (input.BaseStream.Position != input.BaseStream.Length) throw new InvalidDataException("trailing input");
            }
            RejectAndRecover((uint[])inputs[0].Clone());
            Evaluate(inputs, samples, peak, args[1] == "mixed" ? 2 : 1);
            Write(args[5], samples);
            return 0;
        }
        catch (Exception error)
        {
            Console.Error.WriteLine(error.Message);
            return 4;
        }
    }
}
