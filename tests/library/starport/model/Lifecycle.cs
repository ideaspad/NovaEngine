using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Desktop;
using Nova.Gameplay;
using Nova.Language;

// Minimal in-process ABI fixture. No native bridge or library is loaded.
// The gameplay frames are exercised separately through the SDK's command buffer.
internal static unsafe class Lifecycle
{
    private const uint Unsupported = (uint)NovaLangStatus.Unsupported;
    private const uint Conflict = (uint)NovaLangStatus.Conflict;
    private const uint Stale = (uint)NovaLangStatus.Stale;
    private static readonly NovaLangApi* api = (NovaLangApi*)
        RuntimeHelpers.AllocateTypeAssociatedMemory(typeof(Lifecycle), sizeof(NovaLangApi));
    private static NovaLangGame callbacks;
    private static uint nestedStatus;

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Bind(uint* words, uint count, NovaLangApi** output, uint* bad)
    {
        if (count != Native.WordCount || !new ReadOnlySpan<uint>(words, (int)count).SequenceEqual(Native.Layout()))
            return (uint)NovaLangStatus.Incompatible;
        *output = api;
        *bad = uint.MaxValue;
        return 0;
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Batch(NovaLangScope* s, NovaLangBatch* b, NovaLangResult* r) => Unsupported;
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Text(NovaLangScope* s, NovaLangText* t, NovaLangTextResult* r) => Unsupported;
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Begin(NovaLangScope* s, NovaLangRequest* r) => Unsupported;
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Cancel(NovaLangRequest* r) => Unsupported;
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Post(NovaLangRequest* r, ulong v) => Unsupported;
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Stop(NovaLangScope* s) => Unsupported;

    private static Game2D Reenter()
    {
        // Try a second Start from inside the first factory, before Port is published.
        if (nestedStatus == 0)
        {
            nestedStatus = Unsupported;
            NovaLangScope duplicate = new() { id = 1, generation = 2, registration = 3 };
            nestedStatus = callbacks.start(&duplicate);
        }
        return new Port();
    }

    public static void Run()
    {
        *api = new NovaLangApi {
            version = Native.Version, bytes = (uint)sizeof(NovaLangApi), batch = &Batch, copyUtf8 = &Text,
            beginRequest = &Begin, cancelRequest = &Cancel, postCompletion = &Post, requestStop = &Stop
        };
        delegate* unmanaged[Cdecl]<uint*, uint, NovaLangApi**, uint*, uint> bind = &Bind;
        delegate* unmanaged[Cdecl]<nint, NovaLangGame*, uint> enter = &Game.Enter;
        NovaLangGame game = default;
        NovaLangScope first = new() { id = 1, generation = 2, registration = 3 };
        if (GameHost.Bind((nint)bind, &game, Reenter) != 0) throw new Exception("fixture bind");
        callbacks = game;
        if (game.start(&first) != 0 || nestedStatus != Conflict || game.stop(&first) != 0)
            throw new Exception("reentrant registration");
        if (enter((nint)bind, &game) != 0 || game.api != api || game.start(&first) != 0)
            throw new Exception("Starport entry");
        NovaLangGame other = default;
        if (enter((nint)bind, &other) != Conflict || game.start(&first) != Conflict ||
            game.stop(&first) != 0 || game.stop(&first) != Stale)
            throw new Exception("active registration or repeated stop");
        NovaLangScope second = new() { id = 1, generation = 3, registration = 4 };
        if (game.start(&second) != 0 || game.stop(&first) != Stale || game.stop(&second) != 0)
            throw new Exception("stale shutdown interfered with restart");
        Console.WriteLine("Starport entry, reentrant start, rebind, stale stop and restart passed");
    }
}
