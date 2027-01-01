#nullable enable
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Text.Json;
using Nova.Assets;
using Nova.Declarations;
using Nova.Gameplay;
using Nova.Generated;

namespace Nova.Authoring;

public sealed record BoundObject(GameObject Object, SceneValue Source)
{
    public string TypeName { get; init; } = "";
    public string Member { get; init; } = "";
    public int Occurrence { get; init; }
    public IReadOnlyList<string?> SourceNames { get; init; } = [];
}
public sealed record LoadedScene(Scene Scene, string Revision, FieldCatalog Fields, IReadOnlyList<BoundObject> Bindings);
public sealed record InstanceArgument(string Placement, string TypeName, JsonElement Values,
                                      Action<GameObject, SceneValue> Apply);

/// <summary>One verified source revision, reusable across loads and Worlds.</summary>
public sealed class PreparedScene
{
    internal sealed class Instance
    {
        public readonly List<BoundObject> Rows = [];
        public int MaskedFields;
    }

    // InstanceId is local to a World. Weak keys let a discarded scene and
    // its objects go even while a caller keeps the definition for reloading.
    private readonly ConditionalWeakTable<Scene, Instance> instances;
    public SceneDefinition Definition { get; }
    public string Revision { get; }
    public FieldCatalog Fields { get; }

    internal PreparedScene(SceneDefinition definition, string revision, FieldCatalog fields,
                           ConditionalWeakTable<Scene, Instance> instances) =>
        (Definition, Revision, Fields, this.instances) = (definition, revision, fields, instances);

    /// <summary>Load synchronously at a World boundary. Also supports scenes with zero nodes.</summary>
    public LoadedScene Load(World world, LoadSceneMode mode = LoadSceneMode.Single)
    {
        ArgumentNullException.ThrowIfNull(world);
        var scene = world.Scenes.LoadScene(Definition, mode);
        // Empty scenes never run a node callback. Only this path knows which
        // definition produced such a scene without guessing from its GUID.
        instances.GetValue(scene, static _ => new());
        return Resolve(scene);
    }

    /// <summary>Resolve one committed load of Definition. Unloaded and unknown scenes fail closed.</summary>
    public LoadedScene Resolve(Scene scene)
    {
        ArgumentNullException.ThrowIfNull(scene);
        if (!scene.IsLoaded || !instances.TryGetValue(scene, out var instance))
            throw new InvalidOperationException("Scene is not a live instance of this prepared definition.");
        return new(scene, Revision, Fields, instance.Rows.AsReadOnly());
    }
}

/// <summary>Prepare or load a verified project scene. The caller owns the World and frame boundaries.</summary>
public static class ProjectScene
{
    private static void VerifyAdapter()
    {
#if NOVA_PACK_ONLY
        const string profile = "pack";
#else
        const string profile = "preview";
#endif
        // SceneAssets exposes the same calls in both games. The CLR may
        // resolve a different project or profile without any API failure.
        var metadata = typeof(SceneAssets).Assembly.GetCustomAttributes<AssemblyMetadataAttribute>().ToArray();
        bool Matches(string key, string value) =>
            metadata.Where(row => row.Key == key).Select(row => row.Value).SequenceEqual([value]);
        if (!Matches("Nova.Catalog", Catalog.Digest))
            throw new AssetFault("adapter_digest_mismatch", "Nova.SceneAssets.dll", "/Nova.Catalog");
        if (!Matches("Nova.Profile", profile))
            throw new AssetFault("adapter_profile_mismatch", "Nova.SceneAssets.dll", "/Nova.Profile");
    }

    // A placement's JSON pointer ends in "/value". Its serialized field name
    // lives next to the value, and can differ from the declaration's name.
    private static string? SourceName(AssetGraph graph, EffectiveValue layer)
    {
        if (layer.Layer == "default") return null;
        var parts = layer.Path.Split('/').Skip(1)
            .Select(part => part.Replace("~1", "/").Replace("~0", "~")).ToArray();
        if (layer.Layer is "field" or "argument") return parts[^1];
        var owner = layer.Chain.First(guid => graph.Identities.Paths[guid] == layer.File);
        var row = graph.Assets[owner];
        foreach (var part in parts.SkipLast(1))
            row = row.ValueKind == JsonValueKind.Array
                ? row[int.Parse(part, CultureInfo.InvariantCulture)] : row.GetProperty(part);
        return row.GetProperty("field").GetString();
    }

    public static LoadedScene Load(World world, string directory, string sceneKey,
                                   string? pin = null, string? buildId = null, InstanceArgument? argument = null)
        => Prepare(directory, sceneKey, pin, buildId, argument).Load(world);

    /// <summary>Read a candidate without mutating a World. Sources are rechecked at every publication.</summary>
    public static PreparedScene Prepare(string directory, string sceneKey,
                                        string? pin = null, string? buildId = null, InstanceArgument? argument = null)
    {
        // Check the profile before calling any profile-specific method. With
        // the wrong reader the JIT could otherwise fail to resolve its tokens.
#if NOVA_PACK_ONLY
        if (!typeof(PreviewLoader).IsAbstract || !typeof(SourceStore).IsAbstract)
#else
        if (typeof(PreviewLoader).IsAbstract || typeof(SourceStore).IsAbstract)
#endif
            throw new AssetFault("reader_profile_mismatch", "Nova.Assets.dll", "/Nova.Profile");
        if (argument != null && argument.Values.ValueKind != JsonValueKind.Undefined)
            argument = argument with { Values = argument.Values.Clone() };
        return PrepareChecked(directory, sceneKey, pin, buildId, argument);
    }

    private static PreparedScene PrepareChecked(string directory, string sceneKey,
                                                string? pin, string? buildId, InstanceArgument? argument)
    {
#if NOVA_PACK_ONLY
        ArgumentException.ThrowIfNullOrWhiteSpace(pin);
        ArgumentException.ThrowIfNullOrWhiteSpace(buildId);
        var reader = PackReader.Open(directory, pin, buildId);
        reader.CheckGraph(PreviewLoader.Decode(reader.Startup()));
        var files = reader.Complete();
        var graph = PreviewLoader.Decode(files);
        reader.CheckGraph(graph);
        string revision = reader.ContentRevision;
        ReadOnlyMemory<byte> Read(string path) => files[path];
        Action verify = reader.Verify;
#else
        if (pin != null || buildId != null) throw new ArgumentException("Preview expects a project directory.");
        var loader = new PreviewLoader(directory);
        var snapshot = loader.Prepare();
        var graph = snapshot.Graph;
        string revision = snapshot.Digest;
        ReadOnlyMemory<byte> Read(string path) => snapshot.Read(path);
        Action verify = () => loader.Verify(snapshot);
#endif
        const string project = "nova.project.json";
        var declaration = JsonElement.Parse(Read(project).Span).GetProperty("declarations");
        var fields = new FieldCatalog(Read(declaration.GetProperty("path").GetString()!), declaration);
        // These const values are pinned in this client at compile time. Attach
        // additionally checks the actual factory loaded in this process.
        if (fields.Digest != Catalog.Digest || fields.Digest != ProjectFactory.Digest)
            throw new AssetFault("host_digest_mismatch", project, "/declarations/sha256");
        // A different Game.Types can share every name, field ID and type yet
        // carry a different permission set. Read the loaded assembly's literal,
        // not another inlined copy of the host's digest.
        if (!Equals(typeof(Catalog).GetField(nameof(Catalog.Digest))?.GetRawConstantValue(), Catalog.Digest))
            throw new AssetFault("types_digest_mismatch", "Game.Types.dll", "/Catalog/Digest");
        VerifyAdapter();
        var guid = graph.Identities.ResolveKey(sceneKey, project, "/groups/startup/0");
        var instances = new ConditionalWeakTable<Scene, PreparedScene.Instance>();
        void Configure(SceneNode node) => ProjectFactory.Attach(node, fields);
        void Bind(SceneNode node)
        {
            var instance = instances.GetValue(node.GameObject.Scene!, static _ => new());
            BindFields(node, instance);
            if (argument != null && instance.MaskedFields == 0 && node.GameObject == node.Candidates[^1])
                throw new AssetFault("missing_argument_target", "arguments");
        }
        void BindFields(SceneNode node, PreparedScene.Instance instance)
        {
            if (!node.Element.TryGetProperty("components", out var components)) return;
            var occurrences = new Dictionary<string, int>(StringComparer.Ordinal);
            foreach (var component in components.EnumerateArray())
            {
                var id = component.GetProperty("localId").GetString()!;
                var type = component.GetProperty("type").GetString()!;
                int occurrence = occurrences.GetValueOrDefault(type);
                occurrences[type] = occurrence + 1;
                foreach (var row in Catalog.Fields)
                {
                    // Creation-only defaults belong to the generated factory.
                    // Explain only fields with readable asset-layer provenance.
                    const Access visible = Access.Prefab | Access.Read;
                    if (row.TypeName != type || (row.Permissions & visible) != visible) continue;
                    bool target = argument != null && argument.Placement == node.Source.Placements &&
                                  argument.TypeName == type;
                    var source = node.Evaluate(fields, id, row.Name, target ? argument!.Values : default);
                    if (!ProjectFactory.Supports(source.Current.TypeGuid))
                        throw new InvalidOperationException("missing_factory " + source.Current.TypeGuid);
                    if (source.IsMasked)
                    {
                        if (++instance.MaskedFields > 1) throw new AssetFault("ambiguous_argument", "arguments");
                        argument!.Apply(node.GameObject, source);
                    }
                    instance.Rows.Add(new(node.GameObject, source)
                    {
                        TypeName = type, Member = row.Member, Occurrence = occurrence,
                        SourceNames = source.Layers.Select(layer => SourceName(graph, layer)).ToArray()
                    });
                }
            }
        }

        var definition = SceneAssets.Scene(graph, guid, Configure, Bind, verify);
        if (argument != null && graph.Count(guid).Nodes == 0)
            throw new AssetFault("missing_argument_target", "arguments");
        return new(definition, revision, fields, instances);
    }
}
