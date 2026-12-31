using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Threading;
using Nova.Gameplay;
using Nova.Language;

// A game credits its wallet when a purchase completes. A second open game
// cannot own the first game's wallet or receive its unfinished purchases.
internal static unsafe class GameLifetimeConsumer
{
    private const uint Conflict = (uint)NovaLangStatus.Conflict;
    private const uint Failed = (uint)NovaLangStatus.Failed;
    private const uint Stale = (uint)NovaLangStatus.Stale;
    private const uint Unsupported = (uint)NovaLangStatus.Unsupported;
    private static NovaLangApi* table;
    private static NovaLangGame game;
    private static int failures;
    private static int reports;
    private static GameFailure last;

    private static void Observe(GameFailure failure)
    {
        ++reports;
        last = failure;
        NovaLangScope nested = new() { id = 3, generation = 1, registration = 17 };
        Check(game.start(&nested) == Conflict, "diagnostic reentered host");
        throw new Exception("reporter failed");
    }

    private sealed class Wallet : Game2D
    {
        public ulong Balance;
        public int Stops, Settles;
        public bool BadSettle, BadStop;
        public override void Update(ref GameFrame frame) => frame.Draw(1, 0, 0, 1, 1);
        public override uint Deliver(NovaLangRequest request, ulong value)
        {
            Balance = checked(Balance + value);
            return 0;
        }
        public override void Settle(NovaLangRequest request, uint status)
        {
            ++Settles;
            if (BadSettle) throw new Exception("settlement");
        }
        public override void Stop(Session session)
        {
            ++Stops;
            if (BadStop) throw new Exception("shutdown");
        }
    }

    private static void Check(bool ok, string scenario)
    {
        if (ok) return;
        ++failures;
        Console.Error.WriteLine(scenario);
    }

    private static void RaceOwners(nint bind)
    {
        var shared = new Wallet();
        NovaLangGame callbacks = default;
        Check(GameHost.Bind(bind, &callbacks, () => shared) == 0, "owner race bind");
        game = callbacks;
        using var gate = new Barrier(2);
        uint[] starts = { Failed, Failed };
        uint[] stops = { Failed, Failed };
        void Run(int index)
        {
            NovaLangScope scope = new() { id = (uint)index + 1, generation = 15, registration = (ulong)index + 19 };
            gate.SignalAndWait();
            starts[index] = game.start(&scope);
            gate.SignalAndWait();
            stops[index] = game.stop(&scope);
        }
        var peer = new Thread(() => Run(1));
        peer.Start();
        Run(0);
        peer.Join();
        int owner = starts[0] == 0 ? 0 : 1;
        Check(starts[owner] == 0 && starts[1 - owner] == Conflict &&
              stops[owner] == 0 && stops[1 - owner] == Stale && shared.Stops == 1, "owner race");
    }

    // A minimal transport for Native.Bind. Only the generated game callbacks
    // are under test here, so no host service is provided.
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Bind(uint* words, uint count, NovaLangApi** api, uint* bad)
    {
        *api = table;
        *bad = uint.MaxValue;
        return 0;
    }
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Batch(NovaLangScope* scope, NovaLangBatch* batch, NovaLangResult* result) => Unsupported;
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Text(NovaLangScope* scope, NovaLangText* text, NovaLangTextResult* result) => Unsupported;
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Begin(NovaLangScope* scope, NovaLangRequest* key) => Unsupported;
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Cancel(NovaLangRequest* key) => Unsupported;
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Post(NovaLangRequest* key, ulong value) => Unsupported;
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Stop(NovaLangScope* scope) => Unsupported;

    public static int Main()
    {
        NovaLangApi api = new()
        {
            version = Native.Version, bytes = (uint)sizeof(NovaLangApi), batch = &Batch, copyUtf8 = &Text,
            beginRequest = &Begin, cancelRequest = &Cancel, postCompletion = &Post, requestStop = &Stop
        };
        table = &api;
        delegate* unmanaged[Cdecl]<uint*, uint, NovaLangApi**, uint*, uint> bind = &Bind;
        var wallet = new Wallet();
        NovaLangGame callbacks = default;
        bool brokenFactory = true;
        Check(GameHost.Bind((nint)bind, &callbacks, () =>
            brokenFactory ? throw new Exception("factory") : wallet, Observe) == 0, "bind");
        game = callbacks;
        NovaLangScope left = new() { id = 1, generation = 4, registration = 5 };
        NovaLangScope right = new() { id = 2, generation = 1, registration = 6 };
        NovaLangRequest buy = new() { id = 1, generation = 4, registration = 5, serial = 7 };
        NovaLangRequest peer = new() { id = 2, generation = 1, registration = 6, serial = 8 };
        Check(game.start(&left) == Failed && reports == 1 && last.Stage == GameStage.Start &&
              last.Detail.Contains("factory") && last.Scope.id == left.id && last.BuildId == Native.BuildId,
              "factory diagnostic");
        brokenFactory = false;
        Check(game.start(&left) == 0, "first registration");
        var first = wallet;
        uint duplicate = game.start(&right);
        Check(duplicate == Conflict, "two active registrations accepted the same wallet");
        if (duplicate == 0) game.stop(&right);
        wallet = new Wallet();
        Check(game.start(&right) == 0, "failed start leaked slot");
        Check(game.deliver(&buy, ulong.MaxValue) == 0, "credit");
        game.settle(&buy, 0);
        ++buy.serial;
        Check(game.deliver(&buy, 1) == Failed, "overflow crossed the ABI");
        Check(reports == 2 && last.Stage == GameStage.Deliver && last.Scope.registration == left.registration &&
              last.RequestSerial == buy.serial && last.Detail.Contains(nameof(OverflowException)), "delivery diagnostic");
        game.settle(&buy, Failed);
        ++buy.serial;
        Check(game.deliver(&buy, 0) == Failed, "delivery entered a faulted wallet");
        game.settle(&buy, Failed);
        NovaLangScope frame = left;
        frame.frameId = 2;
        Check(game.frame(&frame, 15, 1) == Failed && reports == 2, "frame entered after managed fault");
        Check(first.Balance == ulong.MaxValue && first.Settles == 3, "fault prevented settlement");
        Check(game.deliver(&peer, 10) == 0 && wallet.Balance == 10, "fault propagated to peer");
        wallet.BadSettle = true;
        game.settle(&peer, 0);
        Check(reports == 3 && last.Stage == GameStage.Settle && last.Scope.id == right.id &&
              last.RequestSerial == peer.serial && last.Detail.Contains("settlement"), "settlement diagnostic");
        Check(game.stop(&right) == Failed && wallet.Stops == 1, "lost settlement fault");
        Check(game.stop(&left) == 0 && first.Stops == 1, "error during first cleanup");
        Check(game.stop(&left) == Stale && game.deliver(&buy, 1) == Stale, "retired registration");
        wallet = new Wallet { BadStop = true };
        ++left.registration;
        Check(game.start(&left) == 0, "restart");
        game.settle(&buy, 0);
        Check(game.deliver(&buy, 100) == Stale && wallet.Balance == 0 && wallet.Settles == 0, "late purchase");
        Check(game.stop(&left) == Failed && game.stop(&left) == Stale && wallet.Stops == 1, "failed stop repeated");
        Check(reports == 4 && last.Stage == GameStage.Stop && last.RequestSerial == 0 &&
              last.Detail.Contains("shutdown"), "stop diagnostic");
        wallet.BadStop = false;
        ++left.registration;
        Check(game.start(&left) == 0 && game.stop(&left) == 0, "stopped game cannot be reused");
        Check(GameHost.Bind((nint)bind, &callbacks, () => throw new Exception("silent")) == 0 &&
              callbacks.start(&left) == Failed && reports == 4, "previous reporter survived rebind");
        RaceOwners((nint)bind);
        return failures;
    }
}
