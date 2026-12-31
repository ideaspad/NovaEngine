using System;
using System.Diagnostics;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Nova.Language;

namespace Desktop;

// This project runs one game at a time. The loader owns the table and SDK
// image. Only the explicit Start..Stop interval roots an active instance.
public static unsafe class Game
{
    private const float TargetOpacity = 1.0f;
    private const ulong Blade = 0xc300000000000012UL;
    private const uint Version = 0x4e560102;
    private const int InputWords = 5 + 64;
    private const int CommandWords = 24;
    private const uint Failed = (uint)NovaLangStatus.Failed;
    private const uint Stale = (uint)NovaLangStatus.Stale;
    private const string Bridge = "nova_web_bridge";
    private static nint image;
    private static Instance? active;

    // Windows resolves the two project exports from the executable. The Web
    // build links these same C functions into the browser-wasm module.
    [DllImport(Bridge, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaGameInput(NovaLangScope* scope, uint* words, uint count);

    [DllImport(Bridge, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaGameDraw(NovaLangScope* scope, uint* words, uint count);

    private sealed class Instance(NovaLangScope owner)
    {
        public readonly NovaLangScope Owner = owner;
        public readonly int Gen0 = GC.CollectionCount(0);
        public readonly int Gen1 = GC.CollectionCount(1);
        public readonly int Gen2 = GC.CollectionCount(2);
        public NovaLangHaloToken Halo;
        public NovaLangRequest Request;
        public uint Desired;
        public ulong PostedFrame;
        public bool Delivered, Invalid;

        public bool Owns(NovaLangScope* scope) => scope != null && scope->id == Owner.id &&
            scope->generation == Owner.generation && scope->registration == Owner.registration;
        public bool Owns(NovaLangRequest* request) => request != null && request->id == Owner.id &&
            request->generation == Owner.generation && request->registration == Owner.registration &&
            request->serial != 0 && request->serial == Request.serial;
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint Enter(nint bind, NovaLangGame* output)
    {
        if (output == null) return Failed;
        *output = default;
        try
        {
            uint status = Native.Bind(bind, out nint table, out _);
            if (status != 0) return status;
            if (active != null || (image != 0 && image != table)) return (uint)NovaLangStatus.Conflict;
            if (image == 0 && OperatingSystem.IsWindows())
                NativeLibrary.SetDllImportResolver(typeof(Game).Assembly,
                    static (name, _, _) => name == Bridge ? NativeLibrary.GetMainProgramHandle() : 0);
            image = table;
            *output = new NovaLangGame
            {
                version = Native.Version, bytes = (uint)sizeof(NovaLangGame), api = (NovaLangApi*)image,
                start = &Start, frame = &Frame, stop = &Stop, deliver = &Deliver, settle = &Settle
            };
            return 0;
        }
        catch (Exception) { return Failed; }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Start(NovaLangScope* scope)
    {
        try
        {
            if (active != null || scope == null || scope->registration == 0 || scope->frameId != 0) return Failed;
            var current = new Instance(*scope);
            uint status = new Session(image, *scope).HaloCreate(Blade, 7UL, 1f, ref current.Halo).status;
            if (status == 0) active = current;
            return status;
        }
        catch (Exception) { return Failed; }
    }

    private static void Pair(uint* destination, ulong value)
    {
        destination[0] = (uint)value;
        destination[1] = (uint)(value >> 32);
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Frame(NovaLangScope* scope, ulong now, ulong elapsed)
    {
        try
        {
            long before = GC.GetAllocatedBytesForCurrentThread();
            var current = active;
            if (current == null || !current.Owns(scope) || scope->frameId <= current.PostedFrame ||
                now < elapsed || current.Request.serial != 0 || current.Invalid) return Stale;
            uint* input = stackalloc uint[InputWords];
            input[0] = Version;
            uint status = NovaGameInput(scope, input, InputWords);
            if (status != 0) return status;
            if (input[4] > 64 || input[1] > 1) return Failed;
            if (current.PostedFrame == 0) current.Desired = input[1];
            // Apply each down edge in order. The last intention survives a
            // pending catalog transaction, including a second press.
            for (uint i = 0; i < input[4]; ++i)
                if (input[5 + i] is 0 or 0x102) current.Desired ^= 1;

            var frame = new Session(image, *scope);
            Span<uint> slots = stackalloc uint[] { 0, scope->generation, 1, scope->generation };
            Span<uint> output = stackalloc uint[4];
            uint calls = 0;
            long start = Stopwatch.GetTimestamp();
            NovaLangResult empty = frame.Batch(ReadOnlySpan<uint>.Empty, Span<uint>.Empty);
            long emptyTicks = Stopwatch.GetTimestamp() - start;
            ++calls;
            if (empty.status != 0 || empty.writtenCount != 0 || empty.requiredBytes != 0 || emptyTicks < 0)
                return Failed;

            Span<uint> choice = slots.Slice((int)current.Desired * 2, 2);
            Span<uint> selected = stackalloc uint[2];
            start = Stopwatch.GetTimestamp();
            NovaLangResult single = frame.Batch(choice, selected);
            long singleTicks = Stopwatch.GetTimestamp() - start;
            ++calls;
            if (single.status != 0 || single.writtenCount != 1 || single.requiredBytes != 8 ||
                !choice.SequenceEqual(selected) || singleTicks < 0) return Failed;

            start = Stopwatch.GetTimestamp();
            NovaLangResult batch = frame.Batch(slots, output);
            long ticks = Stopwatch.GetTimestamp() - start;
            ++calls;
            if (batch.status != 0 || batch.writtenCount != 2 || batch.requiredBytes != 16 ||
                !slots.SequenceEqual(output) || ticks < 0) return Failed;
            status = frame.HaloSetOpacity(current.Halo, TargetOpacity).status;
            ++calls;
            if (status != 0) return status;
            status = frame.HaloCommit(current.Halo).status;
            ++calls;
            if (status != 0) return status;
            status = frame.HaloRead(current.Halo, out var actual).status;
            ++calls;
            if (status != 0) return status;
            if (actual.opacity != TargetOpacity || actual.hasLocalId != 1) return Failed;
            status = frame.BeginRequest(ref current.Request);
            ++calls;
            if (status != 0) return status;
            current.PostedFrame = scope->frameId;
            status = frame.PostCompletion(current.Request, current.PostedFrame);
            ++calls;
            if (status != 0) return status;

            uint* words = stackalloc uint[CommandWords];
            words[0] = Version;
            words[1] = output[(int)selected[0] * 2];
            words[2] = (uint)(actual.opacity * 255f + 0.5f);
            Pair(words + 3, actual.textureGuid);
            Pair(words + 5, actual.localId);
            words[7] = empty.writtenCount + single.writtenCount + batch.writtenCount;
            words[8] = empty.requiredBytes + single.requiredBytes + batch.requiredBytes;
            Pair(words + 9, (ulong)ticks);
            Pair(words + 11, (ulong)Stopwatch.Frequency);
            words[13] = 1;
            Pair(words + 14, (ulong)(GC.GetAllocatedBytesForCurrentThread() - before));
            words[16] = (uint)(GC.CollectionCount(0) - current.Gen0);
            words[17] = (uint)(GC.CollectionCount(1) - current.Gen1);
            words[18] = (uint)(GC.CollectionCount(2) - current.Gen2);
            words[19] = calls;
            Pair(words + 20, (ulong)emptyTicks);
            Pair(words + 22, (ulong)singleTicks);
            return NovaGameDraw(scope, words, CommandWords);
        }
        catch (Exception) { return Failed; }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Deliver(NovaLangRequest* ticket, ulong value)
    {
        try
        {
            var current = active;
            if (current == null || !current.Owns(ticket) || current.Delivered || value != current.PostedFrame)
                return Stale;
            current.Delivered = true;
            return 0;
        }
        catch (Exception) { return Failed; }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static void Settle(NovaLangRequest* ticket, uint status)
    {
        var current = active;
        if (current == null) return;
        try
        {
            if (!current.Owns(ticket)) return;
            uint expected = current.Delivered ? 0 : (uint)NovaLangStatus.Cancelled;
            if (status != expected) current.Invalid = true;
            current.Request = default;
            current.Delivered = false;
        }
        catch (Exception) { current.Invalid = true; }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Stop(NovaLangScope* scope)
    {
        try
        {
            var current = active;
            if (current == null || !current.Owns(scope) || scope->frameId != 0) return Stale;
            uint status = new Session(image, *scope).HaloDestroy(current.Halo).status;
            if (status != 0) return status;
            active = null;
            return current.Invalid || current.Request.serial != 0 ? Failed : 0;
        }
        catch (Exception) { return Failed; }
    }
}
