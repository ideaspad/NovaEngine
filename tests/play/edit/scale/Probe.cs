using System;
using System.Diagnostics;
using System.Linq;
using System.Text.Json;
using Nova.Assets;
using Nova.Gameplay;
using Nova.Generated;

// One process, loader and world for the entire edit sequence. A cold check drops
// only the reader's index. Keep the last playable scene even if that check fails.
string root = args[0], scene = args[1], field = args[2];
var loader = new PreviewLoader(root);
using var world = new World();
FieldCatalog? catalog = null;
var view = new ScenePreview(world, scene, node => ProjectFactory.Attach(node, catalog!), _ => { });
PreviewSnapshot? active = null;
int frame = 0;

while (Console.ReadLine() is string command)
{
    bool cold = command switch
    {
        "cold" => true,
        "warm" => false,
        _ => throw new ArgumentException(command)
    };
    object? fault = null;
    var previous = view.Instance;
    var timer = Stopwatch.StartNew();
    try
    {
        var candidate = active == null ? loader.Prepare()
            : loader.PrepareIncremental(cold ? null : active, scene);
        if (catalog == null)
        {
            using var manifest = JsonDocument.Parse(candidate.Read("nova.project.json"));
            catalog = new FieldCatalog(candidate.Read("types.json"), manifest.RootElement.GetProperty("declarations"));
        }
        var pending = view.Prepare(candidate.Graph, candidate.Digest, () => loader.Verify(candidate));
        view.Rebuild(pending);
        active = candidate;
    }
    catch (AssetFault e)
    {
        fault = new { code = e.Code, file = e.File, path = e.Path, offset = e.Offset };
    }
    if (active == null || view.Instance == null || active.Digest != view.AppliedRevision ||
        (fault != null && previous != view.Instance))
        throw new InvalidOperationException("No valid original scene after refresh.");
    var source = active.Graph.Resolve(scene, ["16"], "9", "11", field);
    var obj = view.Instance.Objects.Single(o => o.Source is { Placements: "16", LocalId: "9" });
    var before = obj.Transform.LocalPosition;
    world.Advance(0.5f);
    world.EndFrame();
    timer.Stop();
#if STARFALL
    float value = obj.GetComponent<Starfall.Thruster>()!.Speed;
#elif STARPORT
    float value = obj.GetComponent<Starport.LaunchButton>()!.Width;
#else
#error Select the matching game for this preview build.
#endif
    string[] reads = loader.Reads, parsed = loader.Decoded;
    Console.WriteLine(JsonSerializer.Serialize(new
    {
        pid = Environment.ProcessId, frame = ++frame, ms = timer.Elapsed.TotalMilliseconds,
        digest = active.Digest, fault, value, deltaX = obj.Transform.LocalPosition.X - before.X,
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
    }));
}
