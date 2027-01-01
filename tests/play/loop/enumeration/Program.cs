using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Numerics;
using System.Text.Json;
using System.Threading.Tasks;
using Nova.Gameplay;

internal static class Enumeration
{
    private readonly record struct Result(ulong Sum, int PropertyReads, int Refills);

    private static void Check(bool condition, string reason)
    {
        if (!condition) throw new InvalidOperationException(reason);
    }

    // E3. Count the getter calls at the point of access. Never capture a
    // snapshot outside the timed region, including the single-read case.
    private static Result Snapshot(Scene scene, bool repeat)
    {
        int reads = 0;
        IReadOnlyList<GameObject> Read() { ++reads; return scene.Objects; }
        ulong sum = 0;
        if (repeat)
        {
            for (int i = 0; i < Read().Count; ++i) sum += Read()[i].Id;
        }
        else
        {
            var objects = Read();
            for (int i = 0; i < objects.Count; ++i) sum += objects[i].Id;
        }
        return new(sum, reads, 0);
    }

    private static object Measure(string strategy, Result expected, Func<Result> run)
    {
        const int repeats = 5;
        long[] bytes = new long[repeats];
        double[] milliseconds = new double[repeats];
        long before = GC.GetAllocatedBytesForCurrentThread();
        Result warm = run();
        long warmBytes = GC.GetAllocatedBytesForCurrentThread() - before;
        Check(warm == expected, strategy + " warm-up");
        for (int i = 0; i < repeats; ++i)
        {
            long start = Stopwatch.GetTimestamp();
            before = GC.GetAllocatedBytesForCurrentThread();
            Result sample = run();
            bytes[i] = GC.GetAllocatedBytesForCurrentThread() - before;
            milliseconds[i] = Stopwatch.GetElapsedTime(start).TotalMilliseconds;
            Check(sample == expected, strategy + " value or read count changed");
        }
        return new {
            strategy, warm.Sum, warm.PropertyReads, warm.Refills, warmBytes, bytes, milliseconds,
            medianBytes = bytes.Order().ElementAt(repeats / 2),
            medianMilliseconds = milliseconds.Order().ElementAt(repeats / 2)
        };
    }

#if !BASELINE
    private static Result Refill(Scene scene, List<GameObject> buffer)
    {
        scene.GetObjects(buffer);
        ulong sum = 0;
        for (int i = 0; i < buffer.Count; ++i) sum += buffer[i].Id;
        return new(sum, 0, 1);
    }

    private static void Reject<T>(Action action) where T : Exception
    {
        try { action(); }
        catch (T) { return; }
        throw new InvalidOperationException("Expected rejection " + typeof(T).Name);
    }

    private static void Refresh(Scene scene, List<GameObject> buffer, IReadOnlyList<GameObject> expected)
    {
        scene.GetObjects(buffer);
        Check(buffer.Count == expected.Count && scene.Objects.SequenceEqual(expected), "wrong scene snapshot");
        ulong previous = 0;
        for (int i = 0; i < expected.Count; ++i)
        {
            var obj = buffer[i];
            Check(ReferenceEquals(obj, expected[i]) && obj.IsAlive && obj.Scene == scene &&
                  scene.World.Find(obj.Id) == obj && obj.Id > previous, "membership, order or ownership drift");
            previous = obj.Id;
        }
    }

    private static object Changes(Scene scene, SceneDefinition definition, List<GameObject> buffer)
    {
        var world = scene.World;
        var original = scene.Objects;
        var expected = original.ToList();
        int count = expected.Count, middle = count / 2;
        Refresh(scene, buffer, expected);
        Reject<ArgumentNullException>(() => scene.GetObjects(null!));
        Task.Run(() => Reject<InvalidOperationException>(() => scene.GetObjects(buffer))).GetAwaiter().GetResult();
        Check(buffer.SequenceEqual(original), "failed query touched its destination");

        // A dictionary can reuse a vacant slot. A count-only cache misses this
        // replacement, and iteration in dictionary order puts the new ID early.
        var stale = original[middle];
        var stalePose = stale.Transform;
        var cursor = buffer.GetEnumerator();
        Check(cursor.MoveNext(), "expected a nonempty view");
        stale.Destroy();
        var replacement = scene.Instantiate(new Prefab("unit", b => b.Create(stale.Name), () => { }));
        expected.RemoveAt(middle);
        expected.Add(replacement);
        Check(buffer[middle] == stale && !stale.IsAlive && world.Find(stale.Id) == null &&
              replacement.Id > original[^1].Id, "prior snapshot silently rebound");
        Reject<InvalidOperationException>(() => stalePose.LocalPosition = Vector2.One);
        Reject<InvalidOperationException>(() => buffer[middle].SetActive(false));
        Check(replacement.ActiveSelf && replacement.Transform.LocalPosition == Vector2.Zero, "stale write escaped");
        Refresh(scene, buffer, expected);
        Reject<InvalidOperationException>(() => cursor.MoveNext());
        Check(original[middle] == stale && buffer[^1] == replacement, "old snapshot mutated");

        var resident = world.Create("resident");
        var other = world.Scenes.LoadScene(new SceneDefinition(scene.Guid, b => b.Create("unit"), () => { }),
                                           LoadSceneMode.Additive);
        var anchor = other.Objects.Single();
        expected[1].Transform.SetParent(expected[0].Transform);
        expected[0].SetActive(false);
        replacement.Transform.SetParent(anchor.Transform);
        Check(!expected[1].ActiveInHierarchy && replacement.Scene == scene, "hierarchy changed scene identity");
        Refresh(other, buffer, [anchor]);
        Refresh(scene, buffer, expected);

        // A transfer changes ownership without destroying or creating an
        // object. Exceed the reserved size once and charge that growth here.
        world.Scenes.MoveGameObjectToScene(resident, scene);
        expected.Add(resident);
        long before = GC.GetAllocatedBytesForCurrentThread();
        scene.GetObjects(buffer);
        long growthBytes = GC.GetAllocatedBytesForCurrentThread() - before;
        Check(buffer.Count == count + 1 && buffer.SequenceEqual(expected) && growthBytes > 0,
              "new owner or capacity growth missed");
        int expandedCapacity = buffer.Capacity;
        world.Scenes.MoveGameObjectToScene(resident, other);
        expected.RemoveAt(expected.Count - 1);
        Refresh(other, buffer, [resident, anchor]);
        Refresh(scene, buffer, expected);
        world.Scenes.MoveGameObjectToScene(resident, null);
        Refresh(other, buffer, [anchor]);
        Check(buffer.Capacity == expandedCapacity && resident.IsAlive, "lost reusable capacity");

        expected[0].Destroy();
        expected.RemoveRange(0, 2);
        world.EndFrame();
        Refresh(scene, buffer, expected);
        int afterRemove = buffer.Count;

        GameObject? failed = null;
        Reject<InvalidDataException>(() => scene.Instantiate(new Prefab("failed",
            b => failed = b.Create("candidate"), () => {
                Refresh(scene, buffer, expected);
                throw new InvalidDataException("reject unpublished candidate");
            })));
        Check(failed is { IsAlive: false }, "candidate survived rejection");
        Refresh(scene, buffer, expected);
        var added = scene.Instantiate(new Prefab("add", b => b.Create("added", active: false), () => { }));
        expected.Add(added);
        Refresh(scene, buffer, expected);
        int afterAdd = buffer.Count;
        world.Scenes.UnloadScene(other);
        Refresh(other, buffer, []);
        Check(replacement.IsAlive && replacement.Transform.Parent == null && !anchor.IsAlive, "foreign unload");
        Refresh(scene, buffer, expected);

        var next = world.Scenes.LoadScene(definition);
        world.EndFrame();
        Refresh(scene, buffer, []);
        Check(!scene.IsLoaded && next.InstanceId != scene.InstanceId && resident.IsAlive &&
              expected.All(obj => !obj.IsAlive), "scene replacement");
        Reject<InvalidOperationException>(() => original[0].SetActive(true));
        next.GetObjects(buffer);
        Check(buffer.Count == count && buffer[0].Id > added.Id && buffer.All(obj => obj.ActiveSelf),
              "new generation reused stale state");
        Refresh(next, buffer, next.Objects);
        return new {
            oldInstance = scene.InstanceId, nextInstance = next.InstanceId, removedId = stale.Id,
            replacementId = replacement.Id, afterRemove, afterAdd, nextCount = buffer.Count,
            firstNewId = buffer[0].Id, rejectedCandidateId = failed!.Id, expandedCapacity, growthBytes
        };
    }
#endif

    private static object Run(int count)
    {
        using var world = new World();
        var definition = new SceneDefinition("units", b => {
            for (int i = 0; i < count; ++i) b.Create("unit");
        }, () => { });
        var scene = world.Scenes.LoadScene(definition);
        ulong sum = (ulong)count * (ulong)(count + 1) / 2;
        var attempts = new List<object> {
            Measure("once", new(sum, 1, 0), () => Snapshot(scene, false)),
            Measure("repeated", new(sum, 2 * count + 1, 0), () => Snapshot(scene, true))
        };
#if BASELINE
        return new { count, attempts };
#else
        long before = GC.GetAllocatedBytesForCurrentThread();
        var buffer = new List<GameObject>(count);
        long bufferBytes = GC.GetAllocatedBytesForCurrentThread() - before;
        attempts.Add(Measure("reuse", new(sum, 0, 1), () => Refill(scene, buffer)));
        Check(buffer.Count == count && buffer.Capacity == count, "unexpected buffer growth");
        return new { count, attempts, bufferBytes, changes = Changes(scene, definition, buffer) };
#endif
    }

    private static void Main()
    {
        Check(Environment.GetEnvironmentVariable("DOTNET_TieredCompilation") == "0", "disable tiering");
        Check(typeof(Scene).Assembly != typeof(Enumeration).Assembly, "expected an SDK consumer");
        var report = new {
            runtime = Environment.Version.ToString(),
            runs = new[] { 128, 512, 1024 }.Select(Run).ToArray()
        };
        Console.WriteLine(JsonSerializer.Serialize(report, new JsonSerializerOptions(JsonSerializerDefaults.Web)));
    }
}
