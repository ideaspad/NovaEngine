using System;
using System.IO;
using System.Linq;
using System.Text.Json;
using Nova.Application;
using static Nova.Application.BusinessFormat;

// Consume only the store on private copies. Never load game code or confirm a healthy frame.
internal static class Attempts
{
    private static void Reject(BusinessStore target, BusinessStore.Launch foreign)
    {
        try { target.Confirm(foreign); }
        catch (InvalidDataException e) when (e.Message == "stale_health") { return; }
        throw new InvalidDataException("accepted_foreign_attempt");
    }

    private static void Main(string[] args)
    {
        var keys = new[] { "fall-preview", "fall-pack", "port-preview", "port-pack" };
        Require(args.Length == keys.Length + 1, "four_installations");
        var root = Directory.GetParent(Directory.GetCurrentDirectory())!.FullName;
        var apps = keys.Select(k => Installed(Path.Combine(root, "copies", k, "app"), args[0])).ToArray();
        var saves = keys.Select(k => Path.Combine(root, "pending", k)).ToArray();
        var stores = saves.Select((s, i) => new BusinessStore(s, apps[i])).ToArray();
        var launches = stores.Select(s => s.Select()).ToArray();
        var journals = saves.Select((s, i) => Path.Combine(s, "business",
            apps[i].Manifest.BaselineSha256, "selection.json")).ToArray();
        var pending = journals.Select(File.ReadAllBytes).ToArray();
        Require(launches.Select(l => l.Attempt).Distinct().Count() == keys.Length, "attempt_reuse");
        for (int i = 0; i < keys.Length; ++i)
        {
            var launch = launches[i];
            Require(launch.Generation == 2 && launch.Attempt.HasValue && launch.Reason == null &&
                    launch.Image.Digest == args[i + 1], "pending_candidate");
            var permit = Path.Combine(Path.GetDirectoryName(journals[i])!, "writer.lock");
            Require(new Guid(File.ReadAllBytes(permit)) == launch.Attempt, "attempt_permit");
            Write(keys[i] + ".json", pending[i]);
            for (int j = 0; j < keys.Length; ++j)
            {
                if (j == i) continue;
                Reject(stores[i], launches[j]);
                // Same local generation and attempt, but another project's image must also fail.
                Reject(stores[i], launch with { Image = launches[j].Image });
                Require(File.ReadAllBytes(journals[i]).SequenceEqual(pending[i]) &&
                        new Guid(File.ReadAllBytes(permit)) == launch.Attempt, "foreign_write");
            }
        }
        // No successful submission. A fresh selector must quarantine B before it can return A.
        for (int i = 0; i < keys.Length; ++i)
        {
            var fresh = new BusinessStore(saves[i], apps[i]);
            var fallback = fresh.Select();
            Require(fallback.Image.Digest == apps[i].Digest && fallback.Generation == 3 &&
                    fallback.Attempt == null && fallback.Reason == "unconfirmed", "fallback");
            Reject(fresh, launches[i]);
        }
        Console.WriteLine(JsonSerializer.Serialize(launches.Select(l => new
        {
            ready = l.Image.Digest, attempt = l.Attempt, foreignRejected = keys.Length - 1,
            imageRejected = keys.Length - 1,
            lateRejected = true, fallback = "A"
        })));
    }
}
