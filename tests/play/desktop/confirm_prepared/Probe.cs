using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Threading;
using static Nova.Application.BusinessFormat;

namespace Nova.Application;

// No game entry or issuer. File operations target only this process's private save.
internal static class Probe
{
    private static string mode = "", root = "", candidatePin = "";
    private static Guid slot;
    private static Guid? attempt;
    private static string? error;
    private static readonly List<object> events = [];

    private static void Report(object value)
    {
        Require(!AppDomain.CurrentDomain.GetAssemblies().Any(a => a.GetName().Name == "Game.Business"),
                "game_loaded");
        Console.WriteLine(JsonSerializer.Serialize(value));
        Console.Out.Flush();
    }

    private static void Result() =>
        Report(new { pid = Environment.ProcessId, cut = mode, slot, attempt, candidatePin, error, events });

    internal static void Opening(string path)
    {
        if (mode != "occupied") return;
        Flush(path, "occupied");
        using var other = File.Open(path, FileMode.CreateNew, FileAccess.Write);
        other.WriteByte(42);
    }

    // Inserted around the actual two flush sites in throwaway copies.
    internal static void Flush(string path, string point)
    {
        if (!Path.GetFileName(path).StartsWith("confirm-", StringComparison.Ordinal)) return;
        Require(Path.GetDirectoryName(path) == root, "unexpected_folder");
        if (point == "prepare")
        {
            // Preparing a private file must not monopolize the shared writer.
            using var check = File.Open(Path.Combine(root, "writer.lock"), FileMode.Open, FileAccess.Read, FileShare.None);
            Require(check.Length == 16, "missing_writer_permit");
        }
        events.Add(new { point, file = Path.GetFileName(path) });
        if (mode == "write-failure" && point == "prepare") throw new IOException("injected_write_failure");
        if (mode == "denied" && point == "prepare") throw new UnauthorizedAccessException("injected_denial");
    }

    // The store still holds its writer lock on both sides of the move.
    internal static void Move(string step, string temp, string side)
    {
        if (step != "confirm") return;
        Flush(temp, side);
        if (mode == "confirm-" + side)
        {
            Result();
            Thread.Sleep(Timeout.Infinite);
        }
        if (mode == "error-" + side) throw new IOException("injected_" + side);
    }

    private static void Snapshot(string name)
    {
        Directory.CreateDirectory(name);
        foreach (string path in Directory.GetFiles(root))
            File.Copy(path, Path.Combine(name, Path.GetFileName(path)));
    }

    private static void Exercise(BusinessImage baseline, string save, string candidate)
    {
        var store = new BusinessStore(save, baseline);
        candidatePin = store.Stage(candidate);
        var launch = store.Select();
        attempt = launch.Attempt;
        Require(launch.Image.Digest == candidatePin && attempt != null, "not_trying_candidate");
        using var journal = JsonDocument.Parse(File.ReadAllBytes(Path.Combine(root, "selection.json")));
        slot = journal.RootElement.GetProperty("Ready").GetProperty("Id").GetGuid();
        Snapshot("attempted");
        store.PrepareConfirmation(launch);
        Snapshot("prepared");
        string? temp = Directory.GetFiles(root, "*.next").SingleOrDefault();
        string foreign = Path.Combine(root, slot.ToString("N"), "unexpected-file");
        switch (mode)
        {
            case "corrupt":
                byte[] raw = File.ReadAllBytes(temp!);
                int digit = Array.IndexOf(raw, (byte)':') + 1;
                Require(digit > 0 && raw[digit] == (byte)'3', "unexpected_generation");
                raw[digit] = (byte)'4'; // Same size and valid JSON, different proposed generation.
                File.WriteAllBytes(temp!, raw);
                break;
            case "missing": File.Delete(temp!); break;
            case "stale":
                var other = new BusinessStore(save, baseline);
                var next = other.Select();
                Require(next.Reason == "unconfirmed" && next.Attempt == null &&
                        next.Image.Digest == baseline.Digest, "rival_failed");
                other.DiscardConfirmation();
                break;
            case "revoked":
                File.WriteAllBytes(Path.Combine(root, "writer.lock"), new byte[16]);
                break;
            case "changed":
                using (File.Open(foreign, FileMode.CreateNew, FileAccess.Write)) { }
                File.Copy(foreign, "candidate-extra");
                break;
            case "discard":
                new BusinessStore(save, baseline).DiscardConfirmation();
                break;
        }
        Snapshot("pending");
        try
        {
            if (mode != "discard") store.Confirm(launch);
        }
        catch (InvalidDataException e) when (e.Message is "stale_health" or "candidate_changed")
        { error = e.Message; }
        catch (IOException e) when (e.Message is "injected_before" or "injected_after")
        { error = e.Message; }
        finally
        {
            if (mode == "changed") File.Delete(foreign);
        }
        Snapshot("completed");
        store.DiscardConfirmation();
        store.DiscardConfirmation();
        Result();
    }

    private static void Main(string[] args)
    {
        mode = args[0];
        string save = Path.GetFullPath("save");
        string app = Path.GetFullPath(args[1]);
        SeparateSaves(app, save);
        var baseline = Installed(app, args[2]);
        root = Path.Combine(save, "business", baseline.Manifest.BaselineSha256);
        if (mode == "read")
        {
            var store = new BusinessStore(save, baseline);
            var choice = store.Select();
            Require(choice.Attempt == null, "unexpected_retry");
            store.PrepareConfirmation(choice);
            store.DiscardConfirmation();
            Report(new { pid = Environment.ProcessId, pin = choice.Image.Digest, choice.Generation,
                         choice.Reason, events });
            return;
        }
        Require(!Directory.Exists(save), "occupied_save");
        SeparateSaves(Path.GetFullPath(args[3]), save);
        Exercise(baseline, save, args[3]);
    }
}
