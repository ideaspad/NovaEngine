using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json;
using Nova.Assets;

// Every row starts at the same real, source-only project. The test replaces
// selected input bytes in memory, exactly where a packaged consumer would.
internal static class GraphTest
{
    private static object Project(AssetGraph graph, JsonElement row)
    {
        var values = new List<object>();
        foreach (var request in row.GetProperty("queries").EnumerateArray())
        {
            string guid = request[0].GetString()!;
            var hit = request.GetArrayLength() == 2
                ? graph.ResolveData(guid, request[1].GetString()!)
                : graph.Resolve(guid, request[1].EnumerateArray().Select(p => p.GetString()!).ToArray(),
                    request[2].GetString()!, request[3].GetString()!, request[4].GetString()!);
            values.Add(new {
                hit.TypeGuid, hit.StableId, hit.Layer, hit.File, hit.Path, hit.Target, hit.Chain, hit.Placements,
                Raw = hit.Value.GetRawText(),
                Runtime = hit.Runtime is float f ? BitConverter.SingleToUInt32Bits(f) : hit.Runtime
            });
        }
        var count = graph.Count(row.GetProperty("root").GetString()!);
        return new {
            graph.Identities.Paths, graph.Dependencies, graph.Order, graph.EmitterOrder,
            Sites = graph.Targets.Count, Values = values, Instances = count.Instances.ToString(),
            Nodes = count.Nodes.ToString()
        };
    }

    public static void Main(string[] args)
    {
        const string manifest = "nova.project.json";
        var original = new SourceStore(args[0]).Capture();
        var decl = JsonElement.Parse(original[manifest].Span).GetProperty("declarations");
        var catalog = new FieldCatalog(original[decl.GetProperty("path").GetString()!], decl);
        var baseline = new AssetGraph(original, catalog);
        while (Console.ReadLine() is string line)
        {
            var row = JsonElement.Parse(line);
            var files = new Dictionary<string, ReadOnlyMemory<byte>>(original);
            foreach (var item in row.GetProperty("changes").EnumerateObject())
            {
                if (item.Value.ValueKind == JsonValueKind.Null) files.Remove(item.Name);
                else files[item.Name] = item.Value.GetBytesFromBase64();
            }
            try
            {
                Console.WriteLine(JsonSerializer.Serialize(Project(new AssetGraph(files, catalog), row)));
            }
            catch (AssetFault error)
            {
                Console.WriteLine(JsonSerializer.Serialize(new {
                    error.Code, error.File, error.Path, error.Offset, Chain = error.Data["chain"]
                }));
            }
            if (baseline.Assets.Count != 7 || baseline.Targets.Count != 9)
                throw new InvalidOperationException("changed accepted graph");
        }
    }
}
