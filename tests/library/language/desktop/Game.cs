using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Nova.Language;

namespace Desktop;

// The offline host serializes application instances, with one new request per game frame.
// Service results arrive before the following frame. We only keep values across callbacks.
public static unsafe class Game
{
    private const uint Failed = (uint)NovaLangStatus.Failed;
    private const uint Stale = (uint)NovaLangStatus.Stale;
    private static nint image;
    private static State? active;

    private sealed class State(NovaLangScope owner)
    {
        public readonly NovaLangScope Owner = owner;
        public NovaLangHaloToken Halo;
        public ulong LastSerial;
        public ulong Command;
        public uint Delivered, Settled, Cancelled;
        public bool Invalid;
        public bool Owns(NovaLangScope* scope) => scope != null && scope->id == Owner.id &&
            scope->generation == Owner.generation && scope->registration == Owner.registration;
        public bool Owns(NovaLangRequest* item) => item != null && item->id == Owner.id &&
            item->generation == Owner.generation && item->registration == Owner.registration && item->serial != 0;
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint Enter(nint bind, NovaLangGame* game)
    {
        if (game == null) return (uint)NovaLangStatus.Invalid;
        *game = default;
        try
        {
            uint status = Native.Bind(bind, out nint api, out _);
            if (status != 0) return status;
            if (image != 0 && image != api) return (uint)NovaLangStatus.Incompatible;
            image = api;
            *game = new NovaLangGame
            {
                version = Native.Version, bytes = (uint)sizeof(NovaLangGame), api = (NovaLangApi*)api,
                start = &Start, frame = &Frame, stop = &Stop, deliver = &Deliver, settle = &Settle
            };
            return 0;
        }
        catch (Exception) { return Failed; }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Start(NovaLangScope* owner)
    {
        if (owner == null || owner->frameId != 0 || owner->registration == 0 || active != null) return Stale;
        try
        {
            State state = new(*owner);
            active = state;
            return new Session(image, *owner).HaloCreate(ulong.MaxValue, ulong.MaxValue, 1f, out state.Halo).status;
        }
        catch (Exception) { return Failed; }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Deliver(NovaLangRequest* item, ulong command)
    {
        try
        {
            var state = active;
            if (state == null || !state.Owns(item) || item->serial <= state.LastSerial ||
                state.Command != 0 || state.Delivered != state.Settled) return Stale;
            state.LastSerial = item->serial;
            state.Command = command;
            ++state.Delivered;
            return 0;
        }
        catch (Exception) { return Failed; }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static void Settle(NovaLangRequest* item, uint status)
    {
        var state = active;
        if (state == null) return;
        try
        {
            if (!state.Owns(item)) state.Invalid = true;
            else if (status == (uint)NovaLangStatus.Cancelled && item->serial > state.LastSerial)
            {
                state.LastSerial = item->serial;
                ++state.Cancelled;
            }
            else if (status == 0 && item->serial == state.LastSerial && state.Delivered == state.Settled + 1)
                ++state.Settled;
            else state.Invalid = true;
        }
        catch (Exception) { state.Invalid = true; }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Frame(NovaLangScope* scope, ulong now, ulong elapsed)
    {
        var state = active;
        if (state == null || !state.Owns(scope) || scope->frameId == 0 || elapsed > now) return Stale;
        try
        {
            if (state.Invalid || state.Delivered != state.Settled || state.Cancelled != 0 ||
                state.Settled + 1 != scope->frameId) return Failed;
            var session = new Session(image, *scope);
            ulong command = state.Command;
            state.Command = 0;
            if (session.HaloRead(state.Halo, out var before).status != 0) return Failed;
            if (command != 0)
            {
                float target = command switch { 8 => 0.25f, 9 => 0.75f, 63 => 0.5f, _ => -1f };
                if (session.HaloSetOpacity(state.Halo, target).status != 0 ||
                    session.HaloRead(state.Halo, out var staged).status != 0 || staged.opacity != before.opacity)
                    return Failed;
                if (command == 63) throw new InvalidOperationException("after-stage");
                if (session.HaloCommit(state.Halo).status != 0) return Failed;
            }
            if (session.HaloRead(state.Halo, out var after).status != 0) return Failed;
            Console.WriteLine($"VIEW frame={scope->frameId} command={command} opacity={(int)(after.opacity * 100)}");
            return 0;
        }
        catch (Exception ex)
        {
            try
            {
                Console.WriteLine($"EXCEPTION frame={scope->frameId} generation={scope->generation}" +
                                  $" build={Native.BuildId} type={ex.GetType().Name} phase={ex.Message}");
            }
            catch (Exception) { }
            return Failed;
        }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Stop(NovaLangScope* owner)
    {
        var state = active;
        if (state == null || !state.Owns(owner) || owner->frameId != 0) return Stale;
        try
        {
            if (state.Halo.owner != 0 && new Session(image, *owner).HaloDestroy(state.Halo).status != 0)
                return Failed;
            active = null;
            Console.WriteLine($"DRAIN delivered={state.Delivered} settled={state.Settled} cancelled={state.Cancelled}");
            return state.Invalid || state.Delivered != state.Settled ? Failed : 0;
        }
        catch (Exception) { return Failed; }
    }
}
