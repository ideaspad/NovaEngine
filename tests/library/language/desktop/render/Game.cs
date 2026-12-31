using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Nova.Language;

namespace Desktop;

// One active application per host. Every transfer uses the public Language table.
public static unsafe class Game
{
    private const float TargetOpacity = 0.25f;
    private const ulong Blade = 0xc300000000000012UL;
    private const uint Failed = (uint)NovaLangStatus.Failed;
    private static nint image;
    private static Instance? active;

    private sealed class Instance(NovaLangScope owner)
    {
        public readonly NovaLangScope Owner = owner;
        public NovaLangHaloToken Token;
        public NovaLangRequest Ticket;
        public ulong Value;
        public int Settled;
        public bool Delivered, Invalid;

        public bool Matches(NovaLangScope* scope) => scope != null && scope->id == Owner.id &&
            scope->generation == Owner.generation && scope->registration == Owner.registration;
        public bool Matches(NovaLangRequest* request) => request != null && request->id == Owner.id &&
            request->generation == Owner.generation && request->registration == Owner.registration &&
            request->serial != 0 && request->serial == Ticket.serial;
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint Enter(nint bind, NovaLangGame* game)
    {
        if (game == null) return Failed;
        *game = default;
        try
        {
            uint result = Native.Bind(bind, out nint table, out _);
            if (result != 0) return result;
            if (image != 0 && image != table) return (uint)NovaLangStatus.Incompatible;
            image = table;
            *game = new NovaLangGame
            {
                version = Native.Version, bytes = (uint)sizeof(NovaLangGame), api = (NovaLangApi*)table,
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
            active = current;
            return new Session(image, *scope).HaloCreate(Blade, 7UL, 1f, ref current.Token).status;
        }
        catch (Exception) { return Failed; }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Frame(NovaLangScope* scope, ulong now, ulong elapsed)
    {
        try
        {
            var current = active;
            if (current == null || !current.Matches(scope) || now < elapsed || current.Invalid ||
                current.Ticket.serial != 0 || scope->frameId != (ulong)current.Settled + 1) return Failed;
            if (scope->frameId == 3) return 0;
            var frame = new Session(image, *scope);
            float opacity = scope->frameId == 1 ? TargetOpacity : 1f;
            if (frame.HaloSetOpacity(current.Token, opacity).status != 0 ||
                frame.HaloSetOpacity(current.Token, 1.5f).status != (uint)NovaLangStatus.Invalid ||
                frame.HaloCommit(current.Token).status != 0 ||
                frame.HaloRead(current.Token, out var actual).status != 0 || actual.opacity != opacity ||
                actual.textureGuid != Blade || actual.hasLocalId != 1 || actual.localId != 7) return Failed;
            // Only a value crosses the asynchronous boundary. No managed pointer survives this callback.
            current.Value = (scope->frameId << 32) | BitConverter.SingleToUInt32Bits(actual.opacity);
            if (frame.BeginRequest(ref current.Ticket) != 0) return Failed;
            return frame.PostCompletion(current.Ticket, current.Value);
        }
        catch (Exception) { return Failed; }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Deliver(NovaLangRequest* ticket, ulong value)
    {
        try
        {
            var current = active;
            if (current == null || !current.Matches(ticket) || current.Delivered || current.Value != value) return Failed;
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
            if (!current.Matches(ticket) || status != 0 || !current.Delivered) current.Invalid = true;
            current.Ticket = default;
            current.Delivered = false;
            ++current.Settled;
        }
        catch (Exception) { current.Invalid = true; }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Stop(NovaLangScope* scope)
    {
        try
        {
            var current = active;
            if (current == null || !current.Matches(scope) || scope->frameId != 0) return Failed;
            if (current.Token.owner != 0 && new Session(image, *scope).HaloDestroy(current.Token).status != 0)
                return Failed;
            active = null;
            return current.Invalid || current.Settled != 2 || current.Ticket.serial != 0 ? Failed : 0;
        }
        catch (Exception) { return Failed; }
    }
}
