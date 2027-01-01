using System;
using System.IO;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.ExceptionServices;
using System.Runtime.InteropServices;
using System.Runtime.Loader;
using System.Security.Cryptography;
using System.Text.Json;
using System.Threading;
using Microsoft.Win32.SafeHandles;
using Nova.Application;
using Nova.Gameplay;
using Nova.Language;

// Test-only frame pump. Invoke the installed selector and game entry unchanged.
// The product calls Confirm on its first successful presentation. This pump never
// sends Confirm, so its traces cannot be counted as product health receipts.
internal static class Joint
{
    private static void Require(bool ok, string reason)
    {
        if (!ok) throw new InvalidDataException(reason);
    }

    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame Borrow(Session session, ulong now, ulong elapsed,
                                           ReadOnlySpan<uint> input, Span<uint> commands);

    private sealed class Flight(IApplication game)
    {
        private readonly uint[] commands = new uint[3 + 10 * GameFrame.MaxSprites];
        public ulong Frames { get; private set; }
        public int Gems { get; private set; }
        public uint Face { get; private set; }
        public bool Won { get; private set; }
        public bool Hangar { get; private set; }
        public byte[] Capture() => MemoryMarshal.AsBytes(
            commands.AsSpan(0, checked(3 + (int)commands[2] * 10))).ToArray();

        public void Tick(EdgeKind? edge = null, uint x = 0, uint y = 0)
        {
            const ulong step = 10_000_000;
            uint[] input = [0x4e470002, 960, 540, 0, edge.HasValue ? 1u : 0u, 0, 0,
                            edge == EdgeKind.Capture ? 2u : 0u, 0,
                            256u | (uint)edge.GetValueOrDefault(), 1, x, y];
            commands[0] = input[0];
            commands[1] = commands[2] = 0;
            var frame = Borrow(default, ++Frames * step, step, input.AsSpan(0, edge.HasValue ? 13 : 9), commands);
            game.Update(ref frame);
            Face = 0;
            Won = Hangar = false;
            Gems = 0;
            for (int i = 3; i < 3 + frame.SpriteCount * 10; i += 10)
            {
                uint tag = commands[i + 7], texture = commands[i + 8], color = commands[i + 6];
                if (tag == 3101 && texture == 8) Hangar = true;
                if (tag == 3001 && texture == 9) Won = true;
                if (tag is >= 3010 and <= 3015 && texture == 2 && color == 0xffffffff) ++Gems;
                if (tag is 3016 or 3017 && texture == 5 && color == 0xffd16bff) ++Gems;
                if (tag == 3406) Face = color;
            }
            game.Presented(Frames);
        }

        public void Play(string route)
        {
            Tick();
            Require(Hangar, "missing hangar");
            Tick(EdgeKind.Capture, 480, 490);
            Tick(EdgeKind.Uncapture, 480, 490);
            for (int i = 0; i < 8 && Hangar; ++i) Tick();
            Require(!Hangar, "launch rejected");
            for (int i = 0; i < 2510 && !Won; ++i)
            {
                int t = i % 300;
                if (i < 2400 && t < 2)
                    Tick(t == 0 ? EdgeKind.Capture : EdgeKind.Uncapture, route[i / 300] == 'L' ? 336u : 624u, 400);
                else Tick();
            }
            Require(Won && Gems == (route == "LRLRLRLR" ? 8 : 6), "route did not produce expected result");
        }
    }

    private static FileStream DenyReplace(string path) =>
        File.Open(path, FileMode.Open, FileAccess.Read, FileShare.Read);

    // The pending name can become visible while the first rename still
    // owns a delete handle. Retry only that sharing violation without the
    // exception overhead of File.Open between two consecutive renames.
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
    private static extern SafeFileHandle CreateFileW(string path, uint access, FileShare share,
        nint security, FileMode mode, uint flags, nint template);

    private static SafeFileHandle? TryBlock(string ledger)
    {
        const uint genericRead = 0x80000000;
        var handle = CreateFileW(ledger, genericRead, FileShare.Read, 0, FileMode.Open, 0, 0);
        if (!handle.IsInvalid) return handle;
        int error = Marshal.GetLastPInvokeError();
        handle.Dispose();
        if (error != 32) throw new IOException($"Cannot observe ledger, Win32 error {error}.");
        return null;
    }

    // The inbox and decision are successive atomic replacements of the same file.
    // Watch its length without holding it open, then allow reads but deny the
    // second rename. The parent separately checks for the original pending book
    // and a fully flushed final draft. Missing this window must fail the run.
    private static SafeFileHandle? BlockDecision(string ledger, Flight flight)
    {
        var file = new FileInfo(ledger);
        long empty = file.Length;
        using (var warm = TryBlock(ledger)) Require(warm is not null, "ledger already busy");
        using var ready = new ManualResetEventSlim();
        SafeFileHandle? barrier = null;
        bool done = false;
        var watcher = new Thread(() =>
        {
            using (File.Open(ledger, FileMode.Open, FileAccess.Read, FileShare.None))
            using (var busy = TryBlock(ledger)) Require(busy is null, "sharing violation expected");
            file.Refresh();
            ready.Set();
            while (!Volatile.Read(ref done))
            {
                file.Refresh();
                if (file.Exists && file.Length > empty)
                {
                    while (!Volatile.Read(ref done) && barrier is null)
                        barrier = TryBlock(ledger);
                    break;
                }
            }
        }) { IsBackground = true };
        watcher.Start();
        ready.Wait();
        try { flight.Tick(EdgeKind.Uncapture, 757, 366); }
        finally
        {
            Volatile.Write(ref done, true);
            watcher.Join();
        }
        return barrier;
    }

    // Newer games remove every unpublished draft in a finally block. Pause
    // on the original sharing violation, before stack unwinding, so the parent
    // can read the real bytes. Let the game handle the exception unchanged.
    private static IDisposable? Claim(string mode, string save, Flight flight, bool observe)
    {
        if (!observe) return InvokeClaim(mode, save, flight);
        int thread = Environment.CurrentManagedThreadId;
        bool reported = false;
        void OnFailure(object? sender, FirstChanceExceptionEventArgs args)
        {
            if (reported || Environment.CurrentManagedThreadId != thread ||
                args.Exception is not (IOException or UnauthorizedAccessException)) return;
            reported = true;
            Console.WriteLine($"REPLACE {Environment.ProcessId} {args.Exception.HResult:X8}");
            Console.Out.Flush();
            Console.ReadLine();
        }
        AppDomain.CurrentDomain.FirstChanceException += OnFailure;
        try { return InvokeClaim(mode, save, flight); }
        finally { AppDomain.CurrentDomain.FirstChanceException -= OnFailure; }
    }

    private static IDisposable? InvokeClaim(string mode, string save, Flight flight)
    {
        if (mode == "before") return null;
        flight.Tick(EdgeKind.Capture, 757, 366);
        string ledger = Path.Combine(save, "badge", "ledger", "ledger.json");
        if (mode == "received") return BlockDecision(ledger, flight);
        var barrier = mode switch
        {
            "credential" or "progress" => DenyReplace(Path.Combine(save, "badge", "client", mode + ".json")),
            "delivery" => DenyReplace(ledger),
            _ => null
        };
        flight.Tick(EdgeKind.Uncapture, 757, 366);
        return barrier;
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static void Run(string app, string save, string route, string mode, string expected, bool observe)
    {
        bool hold = mode is not ("play" or "offline");
        const BindingFlags instance = BindingFlags.Instance | BindingFlags.NonPublic;
        var host = typeof(IApplication).Assembly;
        var boot = host.GetType("Nova.Application.BusinessBoot", true)!;
        using var launch = (IDisposable)boot.GetMethod("Open", BindingFlags.Static | BindingFlags.NonPublic)!
            .Invoke(null, [app, save])!;
        string? Property(string name) => (string?)boot.GetProperty(name, instance)!.GetValue(launch);
        Require(Property("Application") == "starfall" && Property("ManifestSha256") == expected, "wrong selection");
        using var game = (IApplication)boot.GetMethod("Create", instance)!.Invoke(launch, null)!;
        Require(game.GetType().FullName == "Project.Game", "unexpected entry");
        var config = JsonSerializer.Deserialize<JsonElement>(File.ReadAllBytes(Path.Combine(app, "application.json")));
        string? Field(string name) => config.GetProperty(name).GetString();
        game.Start(new StartInfo(Path.Combine(app, Field("content")!), Field("contentPin"), Field("buildId"), save));
        string? Receipt(string key)
        {
            string path = Path.Combine(save, "badge", key == "ledger" ? "ledger" : "client", key + ".json");
            return File.Exists(path) ? Convert.ToHexStringLower(SHA256.HashData(File.ReadAllBytes(path))) : null;
        }
        // The account must reconcile at startup, before any fresh claim gesture.
        var start = new { ledger = Receipt("ledger"), progress = Receipt("progress"), credential = Receipt("credential") };
        var flight = new Flight(game);
        flight.Play(route);
        var before = flight.Capture();
        using var barrier = Claim(mode, save, flight, observe);
        var after = mode == "before" ? null : flight.Capture();
        if (!hold)
        {
            uint outcome = mode == "play" ? 0x83f7bbffu : 0xafdaffffu;
            Require(flight.Won && flight.Face == outcome, "claim outcome");
            flight.Tick(EdgeKind.Capture, 757, 366);
            flight.Tick(EdgeKind.Uncapture, 757, 366);
            Require(flight.Face == outcome, "duplicate changed entitlement");
        }
        Console.WriteLine(JsonSerializer.Serialize(new
        {
            pid = Environment.ProcessId, cpuOnly = true, confirmed = false, mode, route, start,
            blocked = barrier is not null,
            version = Property("Version"), manifest = Property("ManifestSha256"),
            module = Property("ModuleSha256"), recovery = Property("Recovery"),
            entry = game.GetType().FullName, flight.Gems, flight.Frames, before, after,
            duplicate = hold ? null : flight.Capture()
        }));
        Console.Out.Flush();
        if (hold)
        {
            Console.ReadLine(); // The parent validates all durable state before terminating this child.
            throw new InvalidOperationException("expected parent termination");
        }
    }

    private static void Main(string[] args)
    {
        Require((args.Length == 5 || (args.Length == 6 && args[5] == "observe" &&
                args[3] is "credential" or "delivery" or "received" or "progress")) &&
                args[2] is "LRLRLRLR" or "LRLRLRRL" &&
                args[3] is "before" or "credential" or "delivery" or "received" or "progress" or "complete"
                           or "offline" or "play",
                "expected app, save, route, mode and pinned selection");
        string app = Path.GetFullPath(args[0]);
        // Resolve references from the checked installation. Never load Game.Business
        // by name: only BusinessBoot.Create may instantiate the selected bytes.
        AssemblyLoadContext.Default.Resolving += (context, name) =>
        {
            string dll = Path.Combine(app, name.Name + ".dll");
            return name.Name != "Game.Business" && File.Exists(dll) ? context.LoadFromAssemblyPath(dll) : null;
        };
        AssemblyLoadContext.Default.ResolvingUnmanagedDll += (_, name) =>
            name is "NovaEffects" or "NovaEffects.dll" ? NativeLibrary.Load(Path.Combine(app, "NovaEffects.dll")) : 0;
        Run(app, args[1], args[2], args[3], args[4], args.Length == 6);
    }
}
