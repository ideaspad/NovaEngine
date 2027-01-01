using System;
using System.IO;
using System.Text.Json;
using Meadow;
using Nova.Assets;
using Nova.Declarations;
using Nova.Gameplay;

static void Emit(object value) => Console.WriteLine(JsonSerializer.Serialize(value));
var loader = new PreviewLoader(args[0]);
using var world = new World();
Mover? runner = null;
PreviewSnapshot? active = null;
const string level = "c639000000000081";
Emit(new { state = "input", process = Environment.ProcessId, catalog = Catalog.Digest, version = Catalog.Version,
           types = typeof(Mover).Assembly.Location, reader = typeof(PreviewLoader).Assembly.Location,
           adapter = typeof(SceneAssets).Assembly.Location });
for (int i = 1; i < args.Length; i++)
{
    string step = Path.GetFileNameWithoutExtension(args[i]);
    if (i > 1)
        File.Copy(args[i], Path.Combine(args[0], "assets", "meadow.json"), overwrite: true);
    try
    {
        var candidate = active == null ? loader.Prepare() : loader.Prepare(active, level);
        var declaration = JsonElement.Parse(candidate.Read("nova.project.json").Span).GetProperty("declarations");
        var catalog = new FieldCatalog(candidate.Read("types.json"), declaration);
        Mover? proposed = null;
        SceneValue? source = null;
        void Configure(SceneNode node)
        {
            foreach (var component in node.Element.GetProperty("components").EnumerateArray())
            {
                if (component.GetProperty("type").GetString() != "Mover" || proposed != null)
                    throw new InvalidDataException("unexpected component");
                var id = component.GetProperty("localId").GetString()!;
                source = node.Evaluate(catalog, id, "speed");
                proposed = node.GameObject.AddComponent<Mover>();
                proposed.Speed = (float)source.Runtime;
            }
        }
        var scene = world.Scenes.LoadScene(SceneAssets.Scene(candidate.Graph, level, Configure, _ => {}, () => loader.Verify(candidate)));
        if (proposed is null || source is null || !proposed.IsAlive || scene != world.Scenes.Main)
            throw new InvalidOperationException("invalid candidate");
        runner = proposed;
        active = candidate;
        world.Advance(0.5f);
        world.EndFrame();
        Emit(new { step, state = "loaded", speed = runner.Speed, x = runner.Transform.Position.X, layer = source.Current.Layer,
            field = source.Current.StableId, type = source.Current.TypeGuid, file = source.Current.File, path = source.Current.Path,
            readerDigest = catalog.Digest, snapshot = active.Digest });
    }
    catch (AssetFault fault)
    {
        Emit(new { step, state = "rejected", code = fault.Code, file = fault.File, path = fault.Path, active = runner?.IsAlive,
            speed = runner?.Speed, x = runner?.Transform.Position.X });
        if (i == 1) return 2;
    }
}
return 0;
