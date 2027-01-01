using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Reflection;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;
using static Nova.Application.BusinessFormat;

namespace Nova.Application;

// Isolate the call boundary. No app launch, signing key or GPU.
internal interface IApplication { }
internal sealed class BusinessStore
{
    internal sealed record Launch(BusinessImage Image, long Generation, Guid? Attempt, string? Reason);
    internal BusinessStore(string root, BusinessImage image) { }
    internal Launch Select() => throw new NotSupportedException();
    internal void Confirm(Launch launch) => Probe.Commit(launch);
}

internal static class Probe
{
    private const BindingFlags Hidden = BindingFlags.Instance | BindingFlags.NonPublic;
    private static readonly ManualResetEventSlim entered = new(), release = new(), ready = new();
    private static readonly List<string> writes = [];
    private static readonly IOException rejected = new("store_failure");
    private static readonly Guid attempt = Guid.NewGuid();
    private static int caller, recorder, commits, polls;
    private static long? returnedMs;
    private static long blockedMs;
    private static DateTime confirmed;
    private static Exception? originalError;
    private static string mode = "", stage = "";
    private static string? surfaced;
    private static bool Command => mode.StartsWith("command", StringComparison.Ordinal);
    private static bool BlockMove => mode.EndsWith("-move", StringComparison.Ordinal);
    private static bool Closing => mode.StartsWith("close", StringComparison.Ordinal);

    internal static void Commit(BusinessStore.Launch launch)
    {
        Require(Environment.CurrentManagedThreadId == caller && ++commits == 1 &&
                launch.Attempt == attempt && launch.Generation == 2, "wrong_commit");
        if (mode == "store-failure") throw rejected;
        confirmed = DateTime.UtcNow;
    }

    // Inserted in the throwaway copy only. Both real flushes and the atomic move stay intact.
    internal static void Mark(string step)
    {
        writes.Add(step);
        if (step == "write")
        {
            recorder = Environment.CurrentManagedThreadId;
            Require((caller == recorder) == Command && commits == 1 && confirmed != default, "wrong_thread_or_order");
            var watch = Stopwatch.StartNew();
            entered.Set();
            Require(release.Wait(15000), "stuck_flush_gate");
            blockedMs = watch.ElapsedMilliseconds;
        }
        Require(recorder == Environment.CurrentManagedThreadId, "writer_changed");
    }

    private static BusinessBoot Fixture(string save)
    {
        var baseline = new BusinessBaseline("fixture", "pack", "windows", "cpu", "none", "test", "", new());
        var manifest = new BusinessManifest(Schema, "B", Entry, Hash([1]), Hash([2]), baseline);
        var image = new BusinessImage(manifest, [1], [3], []);
        var launch = new BusinessStore.Launch(image, 2, attempt, null);
        var boot = (BusinessBoot)Activator.CreateInstance(typeof(BusinessBoot), Hidden, null,
            [save, new BusinessStore(save, image), launch], null)!;
        Invalid(() => boot.ConfirmRealtime(1));
        typeof(BusinessBoot).GetField("started", Hidden)!.SetValue(boot, true);
        Invalid(() => boot.ConfirmRealtime(0));
        return boot;
    }

    private static void Invalid(Action action)
    {
        try { action(); }
        catch (InvalidDataException e) when (e.Message == "health_invalid") { return; }
        throw new InvalidDataException("invalid confirmation accepted");
    }

    private static void Confirm(BusinessBoot boot)
    {
        stage = "confirm";
        var clock = Stopwatch.StartNew();
        if (Command) boot.Confirm(17);
        else boot.ConfirmRealtime(17);
        returnedMs = clock.ElapsedMilliseconds;
        Require(commits == 1 && confirmed != default && release.IsSet == Command, "incorrect_return_order");
        if (Command) return;
        Require(entered.Wait(5000), "no_writer");
        Invalid(() => boot.Confirm(18));
        Invalid(() => boot.ConfirmRealtime(19));
        for (; polls < 100; ++polls) boot.CheckDiagnostic();
        Require(!release.IsSet, "poll_blocked");
        stage = Closing ? "dispose" : "poll";
        ready.Set();
        if (Closing)
        {
            boot.Dispose();
            Require(release.IsSet, "early_disposal");
        }
        else
        {
            Require(release.Wait(5000), "no_release");
            var field = typeof(BusinessBoot).GetField("diagnostic", Hidden)!;
            var timeout = Stopwatch.StartNew();
            while (field.GetValue(boot) != null)
            {
                boot.CheckDiagnostic();
                Require(timeout.ElapsedMilliseconds < 10000, "diagnostic_not_consumed");
                Thread.Sleep(1);
            }
        }
    }

    private static void Window(string save)
    {
        caller = Environment.CurrentManagedThreadId;
        var boot = Fixture(save);
        boot.CheckDiagnostic();
        try { Confirm(boot); }
        catch (Exception e) when (ReferenceEquals(e, rejected) && mode == "store-failure") { surfaced = stage; }
        catch (Exception e) when (BlockMove && ReferenceEquals(e, originalError)) { surfaced = stage; }
        Invalid(() => boot.ConfirmRealtime(20));
        Invalid(() => boot.Confirm(21));
        boot.CheckDiagnostic();
        boot.Dispose();
        boot.Dispose();
        boot.CheckDiagnostic();
    }

    private static void Watch(string save, string target)
    {
        var window = Task.Factory.StartNew(() => Window(save), TaskCreationOptions.LongRunning);
        try
        {
            if (mode == "store-failure") return;
            Require(entered.Wait(5000), "did_not_enter_record");
            if (!Command) Require(ready.Wait(2000), "poll_or_confirmation_blocked");
            Thread.Sleep(1000);
            Require(!window.IsCompleted && writes.Count == 1 && (BlockMove || !File.Exists(target)),
                    "early_publication_or_return");
        }
        finally
        {
            release.Set();
            window.GetAwaiter().GetResult();
        }
    }

    private static void Main(string[] args)
    {
        mode = args[0];
        string root = Directory.CreateDirectory(Path.Combine(args[1], "business")).FullName;
        string target = Path.Combine(root, "health-00.json");
        // Observe the original OS error across the Task boundary, including object identity.
        AppDomain.CurrentDomain.FirstChanceException += (_, e) =>
        {
            if (BlockMove && recorder == Environment.CurrentManagedThreadId &&
                (e.Exception.HResult & 0xffff) is 5 or 32)
                originalError ??= e.Exception;
        };
        using (var blocker = BlockMove
            ? File.Open(target, FileMode.CreateNew, FileAccess.ReadWrite, FileShare.None) : null)
            Watch(args[1], target);
        string? expected = mode switch
        {
            "command-move" or "store-failure" => "confirm", "poll-move" => "poll",
            "close-move" => "dispose", "live" or "command" or "close" => null,
            _ => throw new InvalidDataException("unknown mode")
        };
        Require(surfaced == expected && commits == 1, "missing_or_replayed_failure");
        if (mode == "store-failure")
            Require(writes.Count == 0 && Directory.GetFiles(root).Length == 0, "diagnostic_after_failed_store");
        else
        {
            Require(blockedMs >= 990 && string.Join(",", writes) ==
                (BlockMove ? "write,flushed" : "write,flushed,moved,cursor"), "incorrect_write_order");
            var path = BlockMove ? Path.ChangeExtension(target, ".next") : target;
            using var doc = JsonDocument.Parse(File.ReadAllBytes(path));
            var row = doc.RootElement;
            Require(row.GetProperty("attempt").GetGuid() == attempt &&
                    row.GetProperty("confirmUtc").GetDateTime() >= confirmed, "receipt_before_confirmation");
        }
        Console.WriteLine(JsonSerializer.Serialize(new { mode, commits, caller, recorder, polls, blockedMs,
            returnedMs, surfaced, writes, attempt, pid = Environment.ProcessId, error = originalError?.HResult }));
    }
}
