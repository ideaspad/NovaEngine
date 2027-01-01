// PLTYPE-03. Console only, with a fresh process per launch sample.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Reflection.Metadata;
using System.Reflection.PortableExecutable;
using System.Text.Json;
using System.Text.Json.Serialization;
using Nova.Assets;
using Nova.Declarations;
using Nova.Gameplay;
using Nova.Generated;
using Files = System.Collections.Generic.IReadOnlyDictionary<string, System.ReadOnlyMemory<byte>>;

internal sealed record Sample(string digest, int instances, float value, double startupMs, long startupBytes,
                              double? decodeUs = null, double? bytesPerDecode = null);
internal sealed record Fault(string code, string file, string path);
internal sealed record ReaderInfo(string[] loader, string[] store, string[] nested, string[] references);

[JsonSerializable(typeof(Sample))]
[JsonSerializable(typeof(Fault))]
[JsonSerializable(typeof(ReaderInfo))]
internal partial class Output : JsonSerializerContext { }

internal static class Probe
{
    // Match RFLOAD's compiled-method inspection. Reading PE tables in a separate
    // process neither roots private methods for ILLink nor changes launch timing.
    private static ReaderInfo Inspect(string path)
    {
        using var file = File.OpenRead(path);
        using var pe = new PEReader(file);
        var meta = pe.GetMetadataReader();
        TypeDefinition Type(string name) => meta.TypeDefinitions.Select(meta.GetTypeDefinition)
            .Single(t => meta.GetString(t.Namespace) == "Nova.Assets" && meta.GetString(t.Name) == name);
        string[] Methods(TypeDefinition type)
        {
            if (!type.Attributes.HasFlag(TypeAttributes.Abstract | TypeAttributes.Sealed))
                throw new InvalidDataException("Expected a static pack decoder.");
            return type.GetMethods().Select(h => meta.GetString(meta.GetMethodDefinition(h).Name)).ToArray();
        }
        _ = Type("PackReader");
        var store = Type("SourceStore");
        return new(Methods(Type("PreviewLoader")), Methods(store),
            store.GetNestedTypes().Select(h => meta.GetString(meta.GetTypeDefinition(h).Name)).ToArray(),
            meta.AssemblyReferences.Select(h => meta.GetString(meta.GetAssemblyReference(h).Name))
                .Order(StringComparer.Ordinal).ToArray());
    }

    private static void CheckOmission(string component)
    {
        using var file = File.OpenRead(Path.Combine(AppContext.BaseDirectory, "Game.Types.dll"));
        using var pe = new PEReader(file);
        var meta = pe.GetMetadataReader();
        foreach (var type in meta.TypeDefinitions.Select(meta.GetTypeDefinition))
            if (meta.GetString(type.Namespace) + "." + meta.GetString(type.Name) == component)
                throw new InvalidOperationException("The omission test retained its component.");
        throw new AssetFault("missing_type", "Game.Types.dll", component);
    }

#if GENERIC
    private static Nova.Measurement.Registry Snapshot()
    {
        var source = Catalog.Fields;
        var fields = new Nova.Measurement.Field[source.Length];
        for (int i = 0; i < source.Length; ++i)
        {
            var x = source[i];
            fields[i] = new(x.Guid, x.Id, x.TypeName, x.Name, x.Member, x.Type, x.Unit,
                x.DefaultText, x.MinimumText, x.MaximumText, x.Required, x.Development,
                (Nova.Measurement.Access)x.Permissions);
        }
        return new(Catalog.Digest, Catalog.Version, fields);
    }
#endif

    public static int Main(string[] args)
    {
        try
        {
            if (args.Length == 2 && args[0] == "--inspect")
            {
                Console.WriteLine(JsonSerializer.Serialize(Inspect(args[1]), Output.Default.ReaderInfo));
                return 0;
            }
            if (args.Length == 1) CheckOmission(args[0]);
            Console.WriteLine(JsonSerializer.Serialize(Run(args), Output.Default.Sample));
            return 0;
        }
        catch (AssetFault e)
        {
            Console.WriteLine(JsonSerializer.Serialize(new Fault(e.Code, e.File, e.Path), Output.Default.Fault));
            return 2;
        }
        catch (NotSupportedException e) when (e.StackTrace?.Contains("Nova.Assets.PackReader.Materialize") == true)
        {
            // Keep the original linker failure as well as a stable diagnostic for the report.
            Console.Error.WriteLine(e);
            var failure = new Fault("NotSupportedException", "Nova.Assets.dll", "PackReader.Materialize");
            Console.WriteLine(JsonSerializer.Serialize(failure, Output.Default.Fault));
            return 2;
        }
    }

    private static Sample Run(string[] args)
    {
        int iterations = int.Parse(args[3]);
        long start = Stopwatch.GetTimestamp();
        long before = GC.GetAllocatedBytesForCurrentThread();
#if GENERIC
        var registry = Snapshot();
        var reader = PackReader.Open(args[0], args[1], args[2], registry);
        AssetGraph Decode(Files bytes) => PreviewLoader.Decode(bytes, registry);
#else
        var reader = PackReader.Open(args[0], args[1], args[2]);
        AssetGraph Decode(Files bytes) => PreviewLoader.Decode(bytes);
#endif
        reader.CheckGraph(Decode(reader.Startup()));
        var files = reader.Complete();
        var graph = Decode(files);
        reader.CheckGraph(graph);
        var declaration = JsonElement.Parse(files["nova.project.json"].Span).GetProperty("declarations");
#if GENERIC
        var catalog = new FieldCatalog(files["types.json"], declaration, registry);
#else
        var catalog = new FieldCatalog(files["types.json"], declaration);
#endif
        using var world = new World();
        var instances = new List<GameObject>();
        void Bind(SceneNode node)
        {
            if (node.Element.TryGetProperty("components", out _)) instances.Add(node.GameObject);
        }
#if STARFALL
        const string root = "c211000000000001";
#else
        const string root = "c222000000000001";
#endif
        world.Scenes.LoadScene(SceneAssets.Scene(graph, root,
            node => ProjectFactory.Attach(node, catalog), Bind, reader.Verify));
        world.Advance(.5f);
        world.EndFrame();
        long startupBytes = GC.GetAllocatedBytesForCurrentThread() - before;
        double startupMs = Stopwatch.GetElapsedTime(start).TotalMilliseconds;
        if (instances.Count != 2) throw new InvalidDataException("Expected two placed objects.");
#if STARFALL
        float value = instances[0].GetComponent<Starfall.Thruster>()!.Speed;
        if (instances.Any(obj => obj.GetComponent<Starfall.Thruster>()?.Speed != value ||
                                 obj.Transform.LocalPosition.X != value * .5f))
            throw new InvalidDataException("Thruster movement differs from its bound speed.");
#else
        var buttons = instances.Select(obj => obj.GetComponent<Starport.LaunchButton>()!).ToArray();
        float value = buttons[0].Width;
        if (buttons.Any(button => button.Width != value) ||
            !buttons.Select(button => button.State).Order().SequenceEqual(new[] { 0, 2 }))
            throw new InvalidDataException("LaunchButton did not retain its two states.");
#endif
        if (iterations == 0)
            return new(catalog.Digest, instances.Count, value, startupMs, startupBytes);

        // Decode the same materialized bytes. Exclude pack I/O, scene setup, first
        // use of the generated rows, and JSON output from the steady-state sample.
        for (int i = 0; i < 10; ++i) Decode(files);
        start = Stopwatch.GetTimestamp();
        before = GC.GetAllocatedBytesForCurrentThread();
        for (int i = 0; i < iterations; ++i) Decode(files);
        long decodeBytes = GC.GetAllocatedBytesForCurrentThread() - before;
        double decodeUs = Stopwatch.GetElapsedTime(start).TotalMicroseconds / iterations;
        return new(catalog.Digest, instances.Count, value, startupMs, startupBytes,
                   decodeUs, (double)decodeBytes / iterations);
    }
}
