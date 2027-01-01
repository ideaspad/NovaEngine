#if !NOVA_PACK_ONLY
#nullable enable
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.CompilerServices;
using System.Text.Json;
using Nova.Assets;

// Exercises real file changes only in a new private copy of the S2 project.
internal static class ReadTrace
{
    // Read private storage only to detect a retention regression. All I/O,
    // diagnostics and error assertions below use the ordinary loader API.
    [UnsafeAccessor(UnsafeAccessorKind.Field, Name = "store")]
    private static extern ref SourceStore StoreOf(PreviewLoader reader);

    [UnsafeAccessor(UnsafeAccessorKind.Field, Name = "checks")]
    private static extern ref List<(string[] Paths, long Count)> RunsOf(SourceStore store);

    private static void Require(bool ok, string message)
    {
        if (!ok) throw new InvalidDataException(message);
    }

    private static long Retained()
    {
        GC.Collect();
        GC.WaitForPendingFinalizers();
        return GC.GetTotalMemory(true);
    }

    internal static void Run(string source)
    {
        string[] files = ["nova.project.json", "assets.ids.json", "types.json", "Assets/hangar.json", "Assets/ship.json"];
        var bytes = files.Select(name => File.ReadAllBytes(Path.Combine(source, name))).ToArray();
        const string root = "trace-project";
        if (Directory.Exists(root)) throw new InvalidOperationException("Use a fresh test directory.");
        Directory.CreateDirectory(Path.Combine(root, "Assets"));
        for (int i = 0; i < files.Length; ++i) File.WriteAllBytes(Path.Combine(root, files[i]), bytes[i]);

        var reader = new PreviewLoader(root);
        var snapshot = reader.Prepare();
        var expected = new List<string>(32768);
        var milestones = new List<object>();
        long size = 0;
        int inventory = 0, verified = 0, failures = 0;
        void Count(int length)
        {
            for (int i = 0; i < length; ++i)
            {
                expected.Add(files[i]);
                size += bytes[i].Length;
            }
            inventory += 5;
        }
        void Compare(string phase, int expectedRuns, long repeats)
        {
            var runs = RunsOf(StoreOf(reader));
            Require(runs.Count == expectedRuns && (runs.Count == 0 || runs[^1].Count == repeats),
                    $"unexpected retained trace segments at {phase}");
            long retained = Retained();
            var actual = reader.Reads;
            Require(expected.SequenceEqual(actual) && reader.BytesRead == size &&
                    reader.InventoryCount == inventory, $"trace mismatch at {phase}");
            actual[0] = "caller";
            Require(reader.Reads[0] == files[0], "mutable trace alias");
            milestones.Add(new { phase, segments = runs.Count, repeats, reads = expected.Count, verified, failures, size, inventory, retained });
        }
        void Verify(int count)
        {
            for (int n = 0; n < count; ++n)
            {
                reader.Verify(snapshot);
                Count(files.Length);
                ++verified;
            }
        }
        void Fail(int index, int count)
        {
            string path = Path.Combine(root, files[index]);
            var bad = bytes[index].ToArray();
            bad[0] ^= 1;
            try
            {
                File.WriteAllBytes(path, bad);
                for (int n = 0; n < count; ++n)
                {
                    try { reader.Verify(snapshot); throw new InvalidDataException("accepted altered bytes"); }
                    catch (AssetFault error) when (error.Code == "source_changed" && error.File == files[index])
                    {
                        Count(index + 1);
                        ++failures;
                    }
                }
            }
            finally { File.WriteAllBytes(path, bytes[index]); }
        }

        Count(files.Length);
        Compare("capture", 0, 0);
        Verify(1);
        Compare("first", 1, 1);
        Verify(1);
        Compare("second", 1, 2);
        Verify(2046);
        Compare("success-2048", 1, 2048);
        Fail(3, 1);
        Compare("failure-first", 2, 1);
        Fail(3, 2047);
        Compare("failure-2048", 2, 2048);
        for (int n = 0; n < 64; ++n) Fail(2 + n % 2, 1);
        Compare("alternating-64", 66, 1);
        Verify(3);
        Compare("recovered", 67, 3);
        var prior = snapshot;
        snapshot = reader.Prepare();
        expected.Clear();
        size = inventory = 0;
        Count(files.Length);
        try { reader.Verify(prior); throw new InvalidDataException("accepted stale snapshot"); }
        catch (AssetFault error) when (error.Code == "stale_request") { }
        Compare("prepare-reset", 0, 0);
        Verify(2);
        Compare("after-reset", 1, 2);
        File.WriteAllText("trace.json", JsonSerializer.Serialize(milestones) + "\n");
    }
}
#endif
