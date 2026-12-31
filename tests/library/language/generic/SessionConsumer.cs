using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Nova.Language;

// Standalone managed consumer. Each callback validates the shape received through
// the generated Cdecl slot. Native host execution is tested separately.
internal static unsafe class SessionConsumer
{
    private static NovaLangApi* table;
    private const uint Invalid = (uint)NovaLangStatus.Invalid;

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Bind(uint* words, uint count, NovaLangApi** api, uint* badWord)
    {
        if (count != Native.WordCount || !new ReadOnlySpan<uint>(words, (int)count).SequenceEqual(Native.Layout()))
            return Invalid;
        *api = table;
        *badWord = uint.MaxValue;
        return 0;
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Batch(NovaLangScope* scope, NovaLangBatch* batch, NovaLangResult* result)
    {
        if (scope->id != batch->id || scope->generation != batch->generation || batch->count != 1 ||
            batch->stride != 8 || batch->readableBytes != 8 || batch->capacityBytes != 8) return Invalid;
        new ReadOnlySpan<uint>(batch->input, 2).CopyTo(new Span<uint>(batch->output, 2));
        result->writtenCount = 1;
        return 0;
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Text(NovaLangScope* scope, NovaLangText* text, NovaLangTextResult* result)
    {
        if (text->lengthBytes != 4 || text->capacityBytes != 4 || scope->frameId != 11) return Invalid;
        new ReadOnlySpan<byte>(text->input, 4).CopyTo(new Span<byte>(text->output, 4));
        result->writtenBytes = 4;
        return 0;
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Begin(NovaLangScope* scope, NovaLangRequest* request)
    {
        *request = new NovaLangRequest { id = scope->id, generation = scope->generation,
                                         registration = scope->registration, serial = 13 };
        return 0;
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Cancel(NovaLangRequest* request) => request->serial == 13 ? 0u : Invalid;

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Post(NovaLangRequest* request, ulong value) =>
        request->registration == 9 && value == ulong.MaxValue ? 0u : Invalid;

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Stop(NovaLangScope* scope) => scope->id == 7 && scope->generation == 8 ? 0u : Invalid;

    public static int Main()
    {
        NovaLangApi local = new()
        {
            version = Native.Version, bytes = (uint)sizeof(NovaLangApi),
            batch = &Batch, copyUtf8 = &Text, beginRequest = &Begin, cancelRequest = &Cancel, postCompletion = &Post
        };
        table = &local;
        delegate* unmanaged[Cdecl]<uint*, uint, NovaLangApi**, uint*, uint> bind = &Bind;
        if (Native.Bind((nint)bind, out var api, out _) != (uint)NovaLangStatus.Incompatible || api != 0) return 1;
        local.requestStop = &Stop;
        if (Native.Bind((nint)bind, out api, out _) != 0 || api != (nint)table) return 2;
        Session session = new(api, new NovaLangScope { id = 7, generation = 8, registration = 9, frameId = 11 });
        Span<uint> pairs = stackalloc uint[2];
        var batch = session.Batch(new uint[] { 17, 19 }, pairs);
        if (batch.status != 0 || batch.writtenCount != 1 || pairs[0] != 17 || pairs[1] != 19) return 3;
        Span<byte> bytes = stackalloc byte[4];
        var text = session.CopyUtf8("星\0", bytes);
        if (text.status != 0 || text.writtenBytes != 4 || !bytes.SequenceEqual("星\0"u8)) return 4;
        NovaLangRequest ticket = default;
        if (session.BeginRequest(ref ticket) != 0 || ticket.serial != 13 ||
            session.BeginRequest(ref ticket) != (uint)NovaLangStatus.Conflict) return 5;
        var foreign = ticket;
        foreign.generation++;
        if (session.PostCompletion(foreign, ulong.MaxValue) != (uint)NovaLangStatus.Stale ||
            session.CancelRequest(foreign) != (uint)NovaLangStatus.Stale) return 6;
        if (session.PostCompletion(ticket, ulong.MaxValue) != 0 || session.CancelRequest(ticket) != 0) return 7;
        return session.RequestStop() == 0 ? 0 : 8;
    }
}
