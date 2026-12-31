#nullable enable

using System;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Nova.Assets;
using Nova.Gameplay;

namespace RoomGame;

internal static class Readers
{
    private static readonly TimeSpan Timeout = TimeSpan.FromSeconds(5);

    private static void Check(bool ok, string reason)
    {
        if (!ok) throw new InvalidOperationException(reason);
    }

    // This source-only game uses the digest of the entire validated project as its revision.
    // Reopening identical inputs creates another mount without modifying the files.
    private sealed class Mount
    {
        private readonly PreviewLoader loader;
        private readonly string metadata;
        private readonly string guid;
        private readonly int x;
        public readonly PreviewSnapshot Snapshot;
        public readonly SceneAssetKey Key;
        public string File => metadata[..^5];

        public Mount(string folder, ulong generation)
        {
            loader = new PreviewLoader(folder);
            Snapshot = loader.Prepare();
            var graph = Snapshot.Graph;
            string gate = graph.Identities.ResolveKey("game:rooms/gate", "nova.project.json", "");
            var image = graph.Assets[gate].GetProperty("children")[0].GetProperty("image");
            string local = image.GetProperty("localId").GetString()!;
            guid = graph.Targets[(gate, "/children/0/image")];
            metadata = graph.Identities.Paths[guid];
            var texture = graph.Assets[guid];
            var rect = texture.GetProperty("import").GetProperty("slices").EnumerateArray()
                .Single(item => item.GetProperty("localId").ValueEquals(local)).GetProperty("rect");
            x = rect[0].GetInt32();
            Key = new("game:" + texture.GetProperty("key").GetString() + "#" + local, Snapshot.Digest, generation);
            Check(Key.Key == "game:rooms/lamp#7" && x == 1 && rect[1].GetInt32() == 0 &&
                  rect[2].GetInt32() == 1 && rect[3].GetInt32() == 1, "Wrong texture or selected slice");
        }

        public Scene Open(World world, LoadSceneMode mode = LoadSceneMode.Single) =>
            world.Scenes.LoadScene(Definition(mode), mode);

        public SceneDefinition Definition(LoadSceneMode mode)
        {
            var graph = Snapshot.Graph;
            string name = mode == LoadSceneMode.Single ? "main" : "extra";
            string root = graph.Identities.ResolveKey("game:rooms/" + name, "nova.project.json", "");
            int references = 0;
            return SceneAssets.Scene(graph, root, node =>
            {
                if (!node.Element.TryGetProperty("image", out _)) return;
                Check(graph.Targets[(node.Source.AssetGuid, node.Path + "/image")] == guid, "Wrong image edge");
                ++references;
            }, _ => { }, () =>
            {
                Check(references == 1, "Missing room image");
                loader.Verify(Snapshot);
            });
        }

        public Image Decode() => new(SourceStore.ValidateImage(File, Snapshot.Read(File), Snapshot.Read(metadata)), x);
    }

    // Hold the actual decoded CPU storage until the pool returns the last reference.
    private sealed class Image(SourceTexture texture, int x)
    {
        private SourceTexture? pixels = texture;
        private readonly TaskCompletionSource returned = new(TaskCreationOptions.RunContinuationsAsynchronously);
        private int releases;

        public void Expect(bool red)
        {
            SourceTexture data = pixels ?? throw new InvalidOperationException("Early release");
            var bytes = data.Rgba.Span;
            ReadOnlySpan<byte> green = [0, 255, 0, 255];
            ReadOnlySpan<byte> expected = red ? [255, 0, 0, 255] : [0, 0, 255, 255];
            Check(data.Width == 2 && data.Height == 1 && bytes[..4].SequenceEqual(green) &&
                  bytes.Slice(x * 4, 4).SequenceEqual(expected), "Wrong lamp revision");
        }

        public void Release()
        {
            Interlocked.Increment(ref releases);
            Interlocked.Exchange(ref pixels, null);
            returned.TrySetResult();
        }

        public void ExpectReleased()
        {
            returned.Task.WaitAsync(Timeout).GetAwaiter().GetResult();
            Check(Volatile.Read(ref releases) == 1 && pixels == null, "Expected exactly one image release");
        }
    }

    private static SceneAssetLease<Image> Read(SceneAssetPool<Image> pool, Scene scene, Mount mount)
    {
        var lease = pool.LoadAsync(scene, mount.Key).WaitAsync(Timeout).GetAwaiter().GetResult();
        Check(lease.IsAlive && lease.Key == mount.Key, "Wrong lease identity");
        return lease;
    }

    private static void Retired(SceneAssetLease<Image> lease)
    {
        static void Reject(Action read)
        {
            try { read(); }
            catch (ObjectDisposedException) { return; }
            throw new InvalidOperationException("Expired scene lease accepted");
        }
        Check(!lease.IsAlive, "Stale lease");
        Reject(() => _ = lease.Value);
        Reject(() => lease.Retain());
        lease.Dispose();
        lease.Dispose();
    }

    private static void Versions(Mount red, Mount blue, Mount reopened)
    {
        using var game = new World();
        using var preview = new World();
        Mount[] sources = [red, blue, reopened];
        int loads = 0;
        var pool = new SceneAssetPool<Image>((key, _) =>
        {
            Interlocked.Increment(ref loads);
            return Task.FromResult(sources.Single(item => item.Key == key).Decode());
        }, image => image.Release());
        var main = red.Open(game);
        var side = red.Open(game, LoadSceneMode.Additive);
        var sample = red.Open(preview);
        var primary = Read(pool, main, red);
        var other = Read(pool, side, red);
        var independent = Read(pool, sample, red);
        var retained = primary.Retain();
        var first = primary.Value;
        first.Expect(true);
        Check(first == other.Value && first == independent.Value && first == retained.Value && loads == 1,
              "Same mount decoded more than once");

        game.Scenes.UnloadScene(side);
        Retired(other);
        primary.Value.Expect(true);
        var second = blue.Open(game);
        Retired(primary);
        independent.Value.Expect(true);
        var current = Read(pool, second, blue);
        var updated = current.Value;
        updated.Expect(false);
        var another = current.Retain();
        preview.Scenes.UnloadScene(sample);
        Retired(independent);

        // A -> B -> A while old readers are still in flight. Content repeats, generation does not.
        var last = reopened.Open(game);
        Retired(current);
        var active = Read(pool, last, reopened);
        var final = active.Value;
        Check(first != final && first != updated && updated != final && loads == 3, "Merged distinct mounts");
        retained.Value.Expect(true);
        another.Value.Expect(false);
        final.Expect(true);
        retained.Dispose();
        Retired(retained);
        first.ExpectReleased();
        another.Value.Expect(false);
        another.Dispose();
        Retired(another);
        updated.ExpectReleased();
        active.Value.Expect(true);
        active.Dispose();
        Retired(active);
        game.Scenes.UnloadScene(last);
        final.ExpectReleased();
        first.ExpectReleased();
        updated.ExpectReleased();
        pool.ThrowIfFaulted();
    }

    private static void Cancelled(Task request)
    {
        try { request.WaitAsync(Timeout).GetAwaiter().GetResult(); }
        catch (OperationCanceledException) when (request.IsCanceled) { return; }
        throw new InvalidOperationException("Unloaded scene received a lease");
    }

    // Delay completion itself, without sleeping or depending on thread-pool ordering.
    private static void Pending(Mount mount, bool unloadBoth)
    {
        using var world = new World();
        var a = mount.Open(world);
        var b = mount.Open(world, LoadSceneMode.Additive);
        var pending = new TaskCompletionSource<Image>(TaskCreationOptions.RunContinuationsAsynchronously);
        int loads = 0, cancellations = 0;
        var pool = new SceneAssetPool<Image>((key, token) =>
        {
            Check(key == mount.Key, "Unexpected image request");
            if (Interlocked.Increment(ref loads) != 1) return Task.FromResult(mount.Decode());
            token.Register(() => Interlocked.Increment(ref cancellations));
            return pending.Task;
        }, image => image.Release());
        var first = pool.LoadAsync(a, mount.Key);
        var second = pool.LoadAsync(b, mount.Key);
        world.Scenes.UnloadScene(a);
        Cancelled(first);
        Check(loads == 1 && cancellations == 0 && !second.IsCompleted && a.CancellationToken.IsCancellationRequested,
              "One scene cancelled another subscriber");
        Image original = mount.Decode();
        if (!unloadBoth)
        {
            pending.SetResult(original);
            var remaining = second.WaitAsync(Timeout).GetAwaiter().GetResult();
            Check(remaining.Value == original, "Surviving subscriber lost its result");
            remaining.Value.Expect(true);
            world.Scenes.UnloadScene(b);
            Retired(remaining);
            original.ExpectReleased();
            Check(loads == 1 && cancellations == 0, "A completed read was cancelled or reissued");
            pool.ThrowIfFaulted();
            return;
        }

        world.Scenes.UnloadScene(b);
        Cancelled(second);
        Check(cancellations == 1, "Expected one underlying cancellation");
        var fresh = mount.Open(world);
        Check(a.Guid == fresh.Guid && a.InstanceId != fresh.InstanceId, "Scene was not reopened");
        var newLease = Read(pool, fresh, mount);
        var live = newLease.Value;
        pending.SetResult(original);
        original.ExpectReleased();
        var again = Read(pool, fresh, mount);
        Check(first.IsCanceled && second.IsCanceled && loads == 2 && cancellations == 1 &&
              live != original && live == again.Value, "Late completion changed a reopened scene");
        newLease.Dispose();
        Retired(newLease);
        again.Value.Expect(true);
        world.Scenes.UnloadScene(fresh);
        Retired(again);
        live.ExpectReleased();
        original.ExpectReleased();
        pool.ThrowIfFaulted();
    }

    private static void Reentrant(Mount mount, bool fromPendingLoad)
    {
        using var world = new World();
        var old = mount.Open(world);
        var pending = new TaskCompletionSource<Image>(TaskCreationOptions.RunContinuationsAsynchronously);
        int loads = 0, cancellations = 0;
        var pool = new SceneAssetPool<Image>((key, token) =>
        {
            if (Interlocked.Increment(ref loads) != 1) return Task.FromResult(mount.Decode());
            token.Register(() => Interlocked.Increment(ref cancellations));
            return pending.Task;
        }, image => image.Release());
        var previous = pool.LoadAsync(old, mount.Key);
        Task<SceneAssetLease<Image>>? next = null;
        void Request()
        {
            Check(!old.IsLoaded, "Reentrant request ran before publication");
            next = pool.LoadAsync(world.Scenes.Main!, mount.Key);
        }
        // Either the scene's own callback runs before the pool cleans up, or a superseded
        // load's callback runs before the old scene has even received its cancellation.
        Task<Scene>? superseded = null;
        CancellationTokenRegistration registration = default;
        if (fromPendingLoad)
            superseded = world.Scenes.LoadSceneAsync(token =>
            {
                registration = token.Register(Request);
                return Task.FromResult(mount.Definition(LoadSceneMode.Single));
            });
        else registration = old.CancellationToken.Register(Request);
        var fresh = mount.Open(world);
        registration.Dispose();
        if (superseded != null) Cancelled(superseded);
        Check(world.Scenes.CleanupFailures.Count == 0, "Replacement callback threw");
        Check(fresh != old && fresh.Guid == old.Guid && next != null, "Missing replacement callback");
        Cancelled(previous);
        var late = mount.Decode();
        pending.SetResult(late);
        var lease = next!.WaitAsync(Timeout).GetAwaiter().GetResult();
        var current = lease.Value;
        Check(loads == 2 && cancellations == 1 && current != late,
              $"Replacement joined retired read: loads={loads}, cancellations={cancellations}, pending={fromPendingLoad}");
        late.ExpectReleased();
        current.Expect(true);
        world.Scenes.UnloadScene(fresh);
        Retired(lease);
        current.ExpectReleased();
        late.ExpectReleased();
        pool.ThrowIfFaulted();
    }

    public static void Run(string projectDirectory)
    {
        var red = new Mount(Path.Combine(projectDirectory, "red"), 1);
        var blue = new Mount(Path.Combine(projectDirectory, "blue"), 2);
        var reopened = new Mount(Path.Combine(projectDirectory, "red"), 3);
        var a = red.Snapshot.Hashes;
        var b = blue.Snapshot.Hashes;
        Check(red.Snapshot.Digest == reopened.Snapshot.Digest && red.Snapshot.Digest != blue.Snapshot.Digest &&
              a.Keys.SequenceEqual(b.Keys) && a.Keys.Single(file => a[file] != b[file]) == red.File,
              "Expected two source revisions differing only in the lamp PNG");
        Versions(red, blue, reopened);
        Pending(red, unloadBoth: false);
        Pending(red, unloadBoth: true);
        Reentrant(red, fromPendingLoad: false);
        Reentrant(red, fromPendingLoad: true);
        Console.WriteLine("Readers revisions=2 mounts=3 shared=3 cancelled=3 late=3 reentrant=2 returned=10");
    }
}
