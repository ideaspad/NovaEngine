using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text.Json;
using Nova.Assets;
using Nova.Authoring;
using Nova.Gameplay;
using Nova.Generated;

string root = args[0], key = args[1], guid = args[2], field = args[3];
using var preview = new Preview(root, guid, field);
int index = 0;
while (Console.ReadLine() is string command)
{
    object sample = command switch
    {
        "current" => Load(root, key),
        "edit" or "full" or "scope" => preview.Edit(command),
        "ledger" => Ledger(Path.Combine(root, "assets.ids.json")),
        _ => throw new ArgumentException(command)
    };
    Console.WriteLine(JsonSerializer.Serialize(new { pid = Environment.ProcessId, number = ++index, command, sample }));
}

static object Load(string root, string key)
{
    // A separate world and the installed project client's own cold path. No aliases to preview.
    var timer = Stopwatch.StartNew();
    using var world = new World();
    var scene = ProjectScene.Load(world, root, key);
    var state = Preview.Advance(scene.Scene, world);
    return new { digest = scene.Revision, state, ms = timer.Elapsed.TotalMilliseconds };
}

static object Ledger(string file)
{
    // Independent IO/hash cost check, not a subtraction from the loader's wall clock.
    var timer = Stopwatch.StartNew();
    var bytes = File.ReadAllBytes(file);
    var digest = Convert.ToHexStringLower(SHA256.HashData(bytes));
    if (!bytes.AsSpan().SequenceEqual(File.ReadAllBytes(file))) throw new IOException("Ledger changed.");
    return new { ms = timer.Elapsed.TotalMilliseconds, bytes = bytes.Length * 2L, digest };
}

sealed class Preview : IDisposable
{
    private readonly PreviewLoader loader;
    private readonly World world = new();
    private readonly ScenePreview view;
    private readonly string scene, field;
    private PreviewSnapshot? active;
    private FieldCatalog? catalog;

    public Preview(string root, string guid, string name)
    {
        loader = new PreviewLoader(root);
        scene = guid;
        field = name;
        view = new ScenePreview(world, guid, node => ProjectFactory.Attach(node, catalog!), _ => { });
    }

    public void Dispose() => world.Dispose();

    public static object Advance(Scene scene, World world)
    {
        var objects = scene.Objects.Where(o => o.Source is { LocalId: "9" })
            .OrderBy(o => o.Source!.Placements, StringComparer.Ordinal).ToArray();
        var before = objects.Select(o => o.Transform.LocalPosition.X).ToArray();
        world.Advance(0.5f);
        world.EndFrame();
        return objects.Select((o, i) => new
        {
            id = o.Source!.Placements,
            dx = o.Transform.LocalPosition.X - before[i],
#if STARFALL
            value = o.GetComponent<Starfall.Thruster>()!.Speed,
#elif STARPORT
            value = o.GetComponent<Starport.LaunchButton>()!.Width,
#else
#error Select one project.
#endif
        }).ToArray();
    }

    public object Edit(string command)
    {
        object? fault = null;
        var old = view.Instance;
        double? prepared = null, verified = null;
        bool stale = false;
        var allocated = GC.GetAllocatedBytesForCurrentThread();
        var timer = Stopwatch.StartNew();
        try
        {
            var candidate = command switch
            {
                "full" => loader.PrepareIncremental(null, scene),
                "scope" => loader.Prepare(active!, scene),
                _ => loader.PrepareIncremental(active, scene)
            };
            prepared = timer.Elapsed.TotalMilliseconds;
            var declaration = JsonElement.Parse(candidate.Read("nova.project.json").Span).GetProperty("declarations");
            catalog = new FieldCatalog(candidate.Read("types.json"), declaration);
            var pending = view.Prepare(candidate.Graph, candidate.Digest, () =>
            {
                var started = timer.Elapsed.TotalMilliseconds;
                loader.Verify(candidate);
                verified = timer.Elapsed.TotalMilliseconds - started;
            });
            view.Rebuild(pending);
            active = candidate;
        }
        catch (AssetFault e)
        {
            fault = new { code = e.Code, file = e.File, path = e.Path, offset = e.Offset };
        }
        if (active == null || view.Instance == null || active.Digest != view.AppliedRevision ||
            (fault != null && old != view.Instance))
            throw new InvalidOperationException("No current or previous scene.");
        var source = active.Graph.Resolve(scene, ["18"], "9", "11", field);
        var state = Advance(view.Instance, world);
        timer.Stop();
        allocated = GC.GetAllocatedBytesForCurrentThread() - allocated;
        if (fault != null)
        {
            // A failed candidate must preserve live objects, not a reusable publication token.
            try { loader.Verify(active); }
            catch (AssetFault error) when (error.Code == "stale_request") { stale = true; }
            if (!stale) throw new InvalidOperationException("An old token is still publishable.");
        }
        string[] reads = loader.Reads, parsed = loader.Decoded;
        return new
        {
            ms = timer.Elapsed.TotalMilliseconds, prepared, verified, allocated,
            digest = active.Digest, state, fault, stale, instance = view.Instance.InstanceId,
            source = new
            {
                file = source.File, path = source.Path, layer = source.Layer, runtime = source.Runtime,
                typeGuid = source.TypeGuid, stableId = source.StableId, chain = source.Chain
            },
            stats = new
            {
                mode = loader.Expanded ? "full" : "incremental", readCount = reads.Length,
                parsedCount = parsed.Length, readFiles = reads, parsedFiles = parsed,
                bytesRead = loader.BytesRead, inventoryCount = loader.InventoryCount
            }
        };
    }
}
