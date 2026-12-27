using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Nova.Probe;

// One program for every TEST-010-07 host. Only the platform entry point changes.
public static unsafe class Transport
{
    private const string Library = "nova_transport";
    private const uint Ok = 0, Stale = 3;
    private const uint Pattern = 0xa5a5a5a5;

    [StructLayout(LayoutKind.Sequential)]
    private struct Batch
    {
        public uint Version, Bytes, Id, Generation, Count, Stride, Readable, Capacity;
        public void* Input;
        public void* Output;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct Result
    {
        public uint Status, Required, Written;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct BatchAlignment { public byte Prefix; public Batch Value; }

    [StructLayout(LayoutKind.Sequential)]
    private struct ResultAlignment { public byte Prefix; public Result Value; }

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaProbeLayout(uint* words, uint count);
    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaProbeVector(uint index, uint* words, uint count);
    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaProbeOpen(uint* id, uint* generation);
    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaProbeClose(uint id, uint generation);
    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    private static extern void NovaProbeBatch(Batch* batch, Result* result);
    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaProbeDispatch(uint id, uint generation, uint serial, nint cookie,
        nint callback);

    private static uint Layout()
    {
        Batch b = default;
        Result r = default;
        BatchAlignment ba = default;
        ResultAlignment ra = default;
        static uint Offset(void* first, void* field) => (uint)((byte*)field - (byte*)first);
        uint* words = stackalloc uint[] {
            1, (uint)sizeof(void*), (uint)sizeof(Batch), Offset(&ba, &ba.Value),
            Offset(&b, &b.Version), Offset(&b, &b.Bytes), Offset(&b, &b.Id), Offset(&b, &b.Generation),
            Offset(&b, &b.Count), Offset(&b, &b.Stride), Offset(&b, &b.Readable), Offset(&b, &b.Capacity),
            Offset(&b, &b.Input), Offset(&b, &b.Output), (uint)sizeof(Result), Offset(&ra, &ra.Value),
            Offset(&r, &r.Status), Offset(&r, &r.Required), Offset(&r, &r.Written)
        };
        words[0]++;
        if (NovaProbeLayout(words, 19) != 0) return 0;
        words[0]--;
        words[13]++;
        if (NovaProbeLayout(words, 19) != 0) return 0;
        words[13]--;
        return NovaProbeLayout(words, 19);
    }

    private static bool Check(uint index, uint id, uint generation)
    {
        uint* sample = stackalloc uint[13];
        if (NovaProbeVector(index, sample, 13) != Ok) return false;
        uint[] input = new uint[6];
        uint[] output = new uint[6];
        Array.Fill(output, Pattern);
        fixed (uint* source = input, target = output)
        {
            Batch b = new() { Version = 1, Bytes = (uint)sizeof(Batch), Id = id, Generation = generation,
                Count = sample[0], Stride = sample[1], Readable = sample[2], Capacity = sample[3],
                Input = source, Output = target + 1 };
            switch (sample[4])
            {
                case 0: break;
                case 1: b.Input = b.Output = null; break;
                case 2: b.Input = null; break;
                case 3: b.Output = null; break;
                case 4: b.Input = (byte*)source + 1; break;
                case 5: b.Output = (byte*)target + 5; break;
                case 6: ++b.Version; break;
                case 7: --b.Bytes; break;
                case 8: b.Generation = 0; break;
                default: return false;
            }
            if (b.Input != null) Buffer.MemoryCopy(sample + 5, b.Input, 20, 20);
            Result result = new() { Status = uint.MaxValue, Required = uint.MaxValue, Written = uint.MaxValue };
            NovaProbeBatch(&b, &result);
            if (result.Status != sample[10] || result.Required != sample[11] || result.Written != sample[12])
                return false;
            if (b.Input != null && !new ReadOnlySpan<byte>(b.Input, 20).SequenceEqual(
                    new ReadOnlySpan<byte>(sample + 5, 20))) return false;
            ReadOnlySpan<uint> expected = stackalloc uint[] { 7, 2, 9, 4 };
            for (int i = 0; i < output.Length; ++i)
            {
                uint word = i > 0 && i <= 2 * result.Written ? expected[i - 1] : Pattern;
                if (output[i] != word) return false;
            }
            return true;
        }
    }

    private sealed class Request
    {
        public uint Id, Generation;
        public int Settled, Released, Delivered;
        private GCHandle root;

        public nint Activate(uint id, uint generation)
        {
            Id = id;
            Generation = generation;
            root = GCHandle.Alloc(this);
            return GCHandle.ToIntPtr(root);
        }

        public bool Finish(bool deliver)
        {
            if (!root.IsAllocated) return false;
            ++Settled;
            root.Free();
            ++Released;
            if (deliver) ++Delivered;
            return true;
        }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Complete(nint cookie, uint id, uint generation, uint serial)
    {
        try
        {
            if (GCHandle.FromIntPtr(cookie).Target is not Request active || active.Id != id ||
                active.Generation != generation || serial != 1) return Stale;
            return active.Finish(true) ? Ok : Stale;
        }
        catch (Exception) { return 1; }
    }

    private static int Exercise()
    {
        uint count = Layout();
        if (count != 22) return 1;
        uint id = 0, generation = 0;
        if (NovaProbeOpen(&id, &generation) != Ok) return 2;
        bool open = true;
        Request cancelled = new();
        Request next = new();
        try
        {
            for (uint index = 0; index < count; ++index)
            {
                if (!Check(index, id, generation) || !Check(0, id, generation)) return 100 + (int)index;
            }
            uint oldId = id, oldGeneration = generation;
            cancelled.Activate(id, generation);
            if (!cancelled.Finish(false) || cancelled.Finish(false)) return 3;
            open = false;
            if (NovaProbeClose(id, generation) != Ok) return 4;
            if (NovaProbeOpen(&id, &generation) != Ok) return 5;
            open = true;
            if (oldId == id && oldGeneration == generation) return 6;
            nint cookie = next.Activate(id, generation);
            // Keep the typed Cdecl target locally. Mono WASM P/Invoke accepts
            // the platform-sized address but rejects an FNPTR parameter.
            delegate* unmanaged[Cdecl]<nint, uint, uint, uint, uint> completion = &Complete;
            GC.Collect();
            // Only the live cookie is in scope. Replaying an old value message must
            // not access a freed GCHandle or dispatch into the replacement request.
            for (int i = 0; i < 2; ++i)
                if (NovaProbeDispatch(oldId, oldGeneration, 1, cookie, (nint)completion) != Stale) return 7;
            if (cancelled.Settled != 1 || cancelled.Released != 1 || cancelled.Delivered != 0 ||
                next.Settled != 0 || next.Released != 0 || next.Delivered != 0) return 8;
            if (NovaProbeDispatch(id, generation, 2, cookie, (nint)completion) != Stale ||
                NovaProbeDispatch(id, generation, 1, cookie, (nint)completion) != Ok ||
                next.Delivered != 1 || next.Released != 1 || next.Settled != 1) return 9;
            if (!Check(0, id, generation)) return 10;
            open = false;
            if (NovaProbeClose(id, generation) != Ok) return 11;
            Console.WriteLine($"V04 OK vectors={count} staleCallbacks={cancelled.Delivered} callbacks={next.Delivered} " +
                $"pointerBits={IntPtr.Size * 8} batch={sizeof(Batch)} result={sizeof(Result)} " +
                $"instance={oldId}/{oldGeneration}->{id}/{generation}");
            return 0;
        }
        finally
        {
            cancelled.Finish(false);
            next.Finish(false);
            if (open) NovaProbeClose(id, generation);
        }
    }

    public static int Run()
    {
        try { return Exercise(); }
        catch (Exception error)
        {
            Console.Error.WriteLine(error.GetType().Name + " " + error.Message);
            return 90;
        }
    }
}
