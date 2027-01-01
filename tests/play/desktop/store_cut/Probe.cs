using System;
using System.IO;
using System.Reflection;
using System.Runtime.Loader;
using System.Text.Json;
using System.Threading;
using static Nova.Application.BusinessFormat;

namespace Nova.Application;

// This process tests the journal protocol. It never loads Game.Business.dll or reports game health.
internal static class Probe
{
    private static string cut = "";
    private static Guid? confirming;
    private const BindingFlags Instance = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;

    private static void Report(object record)
    {
        Require(!Array.Exists(AppDomain.CurrentDomain.GetAssemblies(),
                             a => a.GetName().Name == "Game.Business"), "unexpected_game_load");
        Console.WriteLine(JsonSerializer.Serialize(record));
        Console.Out.Flush();
    }

    // These calls exist only in the external build of the interrupted writer. The other
    // process runs the installed, unmodified selector from the pinned Nova.Desktop.dll.
    internal static void Barrier(string step, string side, long generation, Guid slot, Guid? attempt)
    {
        if (cut != step + "-" + side) return;
        Report(new { pid = Environment.ProcessId, cut, generation, slot, attempt = attempt ?? confirming });
        Thread.Sleep(Timeout.Infinite);
    }

    private static object? Get(object instance, string field) =>
        instance.GetType().GetProperty(field, Instance)!.GetValue(instance);

    private static void Reopen(string app, string save, string trust, string hostPin, string a, string b)
    {
        string path = Path.Combine(app, Host);
        var assembly = AssemblyLoadContext.Default.LoadFromAssemblyPath(path);
        Require(assembly.Location == path && Hash(File.ReadAllBytes(assembly.Location)) == hostPin, "installed_host");
        var format = assembly.GetType("Nova.Application.BusinessFormat", true)!;
        var baseline = format.GetMethod("Installed", BindingFlags.Static | BindingFlags.NonPublic)!
            .Invoke(null, new object[] { app, trust })!;
        var type = assembly.GetType("Nova.Application.BusinessStore", true)!;
        var store = Activator.CreateInstance(type, Instance, null, new object[] { save, baseline }, null)!;
        var selected = type.GetMethod("Select", Instance)!.Invoke(store, null)!;
        var image = Get(selected, "Image")!;
        var manifest = Get(image, "Manifest")!;
        var pin = (string)Get(image, "Digest")!;
        var version = (string)Get(manifest, "Version")!;
        var attempt = (Guid?)Get(selected, "Attempt");
        Require((pin == a && version == "A") || (pin == b && version == "B"), "unexpected_image");
        // Only ready-after creates a fresh attempt on restart. Complete the store-level
        // transition here to verify durability on one more cold read. No health record.
        if (attempt != null)
        {
            Require(pin == b, "unexpected_attempt");
            type.GetMethod("Confirm", Instance)!.Invoke(store, new[] { selected });
        }
        Report(new { pid = Environment.ProcessId, hostPin, version, pin, attempt,
                     generation = Get(selected, "Generation"), reason = Get(selected, "Reason"),
                     module = Get(manifest, "ModuleSha256"), cpuConfirm = attempt != null });
    }

    private static int Main(string[] args)
    {
        try
        {
            Require(args.Length is 7 or 8, "arguments");
            string app = Path.GetFullPath(args[1]), save = Path.GetFullPath(args[2]);
            SeparateSaves(app, save);
            var original = Installed(app, args[3]);
            Require(original.Manifest.Baseline.Files[Host] == args[4] && original.Digest == args[5],
                    "installed_identity");
            if (args[0] == "read")
            {
                Require(args.Length == 7, "candidate_source_forbidden");
                Reopen(app, save, args[3], args[4], args[5], args[6]);
                return 0;
            }
            Require(args.Length == 8, "candidate_source_required");
            cut = args[0];
            var store = new BusinessStore(save, original);
            Require(store.Stage(args[7]) == args[6], "staged_identity");
            var launch = store.Select();
            Require(launch.Image.Digest == args[6] && launch.Attempt != null, "attempt_identity");
            confirming = launch.Attempt;
            store.Confirm(launch);
            throw new InvalidDataException("missing_cut");
        }
        catch (Exception error)
        {
            Console.Error.WriteLine(error.GetBaseException().Message);
            return 2;
        }
    }
}
