using System;
using System.IO;
using System.Reflection;
using System.Runtime.Loader;
using System.Text.Json;
using static Nova.Application.BusinessFormat;

namespace Nova.Application;

// Standalone CPU probe. No Start, render loop or presentation. The reserved submission
// value is artificial, only to exercise ordering inside the installed BusinessBoot.Confirm.
internal static class Outcome
{
    private const BindingFlags Instance = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;
    private const BindingFlags Static = BindingFlags.Static | BindingFlags.NonPublic;
    private static string mode = "";
    private static string? reached;
    private static Guid? tokenAtFault;
    private static FileStream? blocker;
    private static object? choice;
    private static string? entry, error, retry;
    private const ulong CpuSubmission = ulong.MaxValue;

    // Inserted into the throwaway writer only. Readback failures use real Windows file sharing.
    internal static void Fault(string step, string where, string journal, Guid? token)
    {
        string point = step + "-" + where;
        if (mode != point && mode != point + "-locked") return;
        Require(reached == null && (step != "attempt" || token != null), "duplicate_fault");
        reached = point;
        tokenAtFault = token;
        if (mode.EndsWith("-locked", StringComparison.Ordinal))
        {
            blocker = File.Open(journal, FileMode.Open, FileAccess.Read, FileShare.None);
            if (where == "before-move") return; // The real move and readback are both denied.
        }
        throw new IOException("simulated-" + point);
    }

    private static object? Get(object x, string name) => x.GetType().GetProperty(name, Instance)!.GetValue(x);
    private static object? Call(object x, string name, params object[] args) =>
        x.GetType().GetMethod(name, Instance)!.Invoke(x, args);

    private static void Selected(object launch)
    {
        var image = Get(launch, "Image")!;
        var manifest = Get(image, "Manifest")!;
        choice = new
        {
            version = Get(manifest, "Version"), pin = Get(image, "Digest"), module = Get(manifest, "ModuleSha256"),
            generation = Get(launch, "Generation"), attempt = Get(launch, "Attempt"), reason = Get(launch, "Reason")
        };
    }

    private static void Inject(string save, BusinessImage original)
    {
        var store = new BusinessStore(save, original);
        try
        {
            var launch = store.Select();
            Selected(launch);
            if (mode == "confirm-after-move") store.Confirm(launch);
        }
        catch (InvalidDataException e) when (e.Message == "attempt_unknown") { error = e.Message; }
        catch (IOException e) when ((e.HResult & 0xffff) == 32) { error = "sharing_violation"; }
        catch (IOException e) when (e.Message == "simulated-confirm-after-move") { error = e.Message; }
        Require(reached != null, "missed_fault");
    }

    private static void InstalledCase(string app, string save, BusinessImage original, string[] args)
    {
        string path = Path.Combine(app, Host);
        var host = AssemblyLoadContext.Default.LoadFromAssemblyPath(path);
        Require(host.Location == path && Hash(File.ReadAllBytes(path)) == args[4], "installed_host");
        if (mode == "stage")
        {
            var format = host.GetType("Nova.Application.BusinessFormat", true)!;
            var image = format.GetMethod("Installed", Static)!.Invoke(null, [app, args[3]])!;
            var store = Activator.CreateInstance(host.GetType("Nova.Application.BusinessStore", true)!,
                                                 Instance, null, [save, image], null)!;
            Require((string?)Call(store, "Stage", args[7]) == args[6], "wrong_stage");
            return;
        }
        string root = Path.Combine(save, "business");
        if (mode == "attempt-lock")
            blocker = File.Open(Path.Combine(root, original.Manifest.BaselineSha256, "selection.json"),
                                FileMode.Open, FileAccess.Read, FileShare.Read);
        var type = host.GetType("Nova.Application.BusinessBoot", true)!;
        using var boot = (IDisposable)type.GetMethod("Open", Static)!.Invoke(null, [app, save])!;
        Selected(type.GetField("launch", Instance)!.GetValue(boot)!);
        if (mode is not ("health-write" or "health-move" or "health-retry")) return;
        AssemblyLoadContext.Default.Resolving += (context, name) =>
        {
            string file = name.Name + ".dll";
            return original.Manifest.Baseline.Files.ContainsKey(file)
                ? context.LoadFromAssemblyPath(Path.Combine(app, file)) : null;
        };
        using var game = (IDisposable)Call(boot, "Create")!;
        entry = game.GetType().FullName;
        if (mode != "health-retry")
        {
            // An empty placeholder in this private save denies either writing or replacing it.
            string name = mode == "health-write" ? "health-00.next" : "health-00.json";
            blocker = File.Open(Path.Combine(root, name), FileMode.CreateNew, FileAccess.ReadWrite, FileShare.None);
        }
        try { Call(boot, "Confirm", CpuSubmission); }
        catch (TargetInvocationException e) when (e.GetBaseException() is IOException io &&
                                                 (io.HResult & 0xffff) == 32) { error = "sharing_violation"; }
        catch (TargetInvocationException e) when (e.GetBaseException() is UnauthorizedAccessException denied &&
                                                 (denied.HResult & 0xffff) == 5) { error = "access_denied"; }
        try { Call(boot, "Confirm", CpuSubmission); }
        catch (TargetInvocationException e) when (e.GetBaseException() is InvalidDataException bad &&
                                                 bad.Message == "health_invalid") { retry = "health_invalid"; }
    }

    private static int Main(string[] args)
    {
        try
        {
            Require(args.Length is 7 or 8, "arguments");
            mode = args[0];
            string app = Path.GetFullPath(args[1]), save = Path.GetFullPath(args[2]);
            SeparateSaves(app, save);
            var original = Installed(app, args[3]);
            string hostPin = args[4];
            Require(original.Manifest.Baseline.Files[Host] == hostPin && original.Digest == args[5],
                    "installed_identity");
            bool installed = mode is "stage" or "read" or "attempt-lock"
                                  or "health-write" or "health-move" or "health-retry";
            Require((mode == "stage") == (args.Length == 8), "candidate_only_at_stage");
            if (installed) InstalledCase(app, save, original, args);
            else Inject(save, original);
            bool loaded = Array.Exists(AppDomain.CurrentDomain.GetAssemblies(),
                                       a => a.GetName().Name == "Game.Business");
            Console.WriteLine(JsonSerializer.Serialize(new { pid = Environment.ProcessId, cpuOnly = true, hostPin,
                mode, installed, blocked = blocker != null, reached, tokenAtFault, choice, error, loaded, entry, retry }));
            return 0;
        }
        catch (Exception e)
        {
            Console.Error.WriteLine(e.GetBaseException());
            return 2;
        }
        finally { blocker?.Dispose(); }
    }
}
