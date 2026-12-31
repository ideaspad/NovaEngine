using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Text.Json;
using Nova.Assets;

// One process. Only a checked and reverified graph may become current.
var store = typeof(SourceStore);
if (!store.IsSealed || !store.IsAbstract || store.GetNestedType("Snapshot", BindingFlags.NonPublic) != null ||
    store.GetMethods(BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static)
         .Any(m => m.Name is "Capture" or "Read" or "Verify" or "Scan" or "Locate" or "Inventory"))
    throw new InvalidDataException("Project access present in delivery target");

string directory = args.Single();
PackReader? reader = null;
AssetGraph? staged = null, active = null;
string? revision = null;
int generation = 0;

static int Width(AssetGraph? graph) => graph == null ? 0 :
    graph.Assets["c300000000000024"].GetProperty("children")[1].GetProperty("layout").GetProperty("width").GetInt32();

AssetGraph Load(IReadOnlyDictionary<string, ReadOnlyMemory<byte>> input)
{
    JsonElement declarations = JsonElement.Parse(input["nova.project.json"].Span).GetProperty("declarations");
    var graph = new AssetGraph(input, new FieldCatalog(input["types.json"], declarations));
    reader!.CheckGraph(graph);
    return graph;
}

object Run(JsonElement command)
{
    string? op = command.GetProperty("op").GetString();
    switch (op)
    {
        case "open":
            reader = null;
            staged = null;
            reader = PackReader.Open(directory, command.GetProperty("digest").GetString()!,
                command.GetProperty("build").GetString()!,
                command.TryGetProperty("target", out var platform) ? platform.GetString()! : "windows",
                command.TryGetProperty("abi", out var abi) ? abi.GetUInt32() : 1);
            break;
        case "startup":
        case "complete":
            staged = null;
            staged = Load(op == "startup" ? reader!.Startup() : reader!.Complete());
            break;
        case "verify":
            reader!.Verify();
            break;
        case "commit":
            var next = staged ?? throw new AssetFault("no_candidate", "");
            staged = null;
            reader!.Verify();
            active = next;
            revision = reader.ContentRevision;
            ++generation;
            break;
        case "alias":
            return new { guid = staged!.Identities.ResolveKey(command.GetProperty("key").GetString()!, "test", "") };
        default: throw new InvalidDataException("Unknown test operation");
    }
    return new { reads = reader!.Reads, candidate = Width(staged), paths = staged?.Identities.Paths,
        active = Width(active), generation, revision, count = staged?.Assets.Count ?? 0 };
}

while (Console.ReadLine() is string line)
{
    try { Console.WriteLine(JsonSerializer.Serialize(Run(JsonElement.Parse(line)))); }
    catch (AssetFault error)
    {
        Console.WriteLine(JsonSerializer.Serialize(new {
            error = error.Code, file = error.File, path = error.Path, offset = error.Offset, active = Width(active),
            generation, revision, reads = reader?.Reads ?? (error.Data["reads"] as string[] ?? Array.Empty<string>())
        }));
    }
}
