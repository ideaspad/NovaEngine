using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;
using Nova.Assets;

// Keep one live consumer while the driver edits its private project. It has
// no file-writing commands and never accepts an arbitrary read path.
var store = new SourceStore(args.Single());
IReadOnlyDictionary<string, ReadOnlyMemory<byte>>? current = null;
var pending = new Dictionary<string, IReadOnlyDictionary<string, ReadOnlyMemory<byte>>>();
SourceIdentity? identities = null;
var options = new JsonDocumentOptions { MaxDepth = 256, AllowDuplicateProperties = false };

static string[] Paths(JsonElement request) =>
    request.GetProperty("paths").EnumerateArray().Select(p => p.GetString()!).ToArray();

JsonElement Read(IReadOnlyDictionary<string, ReadOnlyMemory<byte>> files, string name)
{
    try { return JsonElement.Parse(files[name].Span, options); }
    catch (JsonException) { throw new AssetFault("invalid_json", name); }
}

int Width(IReadOnlyDictionary<string, ReadOnlyMemory<byte>> files)
    => Read(files, "assets/panel.json").GetProperty("children")[1].GetProperty("layout").GetProperty("width").GetInt32();

object Run(JsonElement request)
{
    switch (request.GetProperty("op").GetString())
    {
        case "capture":
            var input = store.Capture();
            var project = JsonElement.Parse(input["nova.project.json"].Span, options);
            string types = project.GetProperty("declarations").GetProperty("path").GetString()!;
            var json = input.Where(pair => pair.Key != "nova.project.json" && pair.Key != types &&
                !pair.Key.EndsWith(".png", StringComparison.Ordinal)).ToDictionary(
                    pair => pair.Key, pair => JsonElement.Parse(pair.Value.Span, options));
            identities = new SourceIdentity(json, project.GetProperty("namespace").GetString()!);
            current = input;
            return new { paths = identities.Paths, reads = store.Reads };
        case "verify":
            store.Verify(current!);
            return new { reads = store.Reads };
        case "prepare":
        {
            var candidate = store.Capture(current!, Paths(request));
            var changed = candidate.Keys.Where(name => !candidate[name].Equals(current![name])).Order().ToArray();
            foreach (string name in changed)
            {
                if (name.EndsWith(".png", StringComparison.Ordinal)) continue;
                var edited = Read(candidate, name);
                // Isolate the store from the full graph. Resolve the same
                // sword binding used by the integrated preview on this fixture.
                if (name == "assets/sword.json")
                {
                    var texture = edited.GetProperty("children")[0].GetProperty("components")[1]
                        .GetProperty("fields").GetProperty("texture");
                    identities!.Resolve(texture, "Texture", name, "/children/0/components/1/fields/texture");
                }
            }
            pending.Add(request.GetProperty("id").GetString()!, candidate);
            return new { reads = store.Reads, changed, staged = Width(candidate), active = Width(current!) };
        }
        case "commit":
        {
            if (!pending.Remove(request.GetProperty("id").GetString()!, out var candidate))
                throw new AssetFault("unknown_request", "");
            if (request.TryGetProperty("paths", out _)) store.Verify(candidate, Paths(request));
            else store.Verify(candidate);
            current = candidate;
            return new { reads = store.Reads, active = Width(current) };
        }
        case "foreign":
            new SourceStore(args.Single()).Capture(current!, Paths(request));
            throw new InvalidDataException("Accepted foreign input");
        case "active":
            return new { active = Width(current!) };
        case "resolve":
            return new { guid = identities!.Resolve(request.GetProperty("target"),
                request.GetProperty("kind").GetString()!, request.GetProperty("file").GetString()!, "/ref") };
        case "key":
            return new { guid = identities!.ResolveKey(request.GetProperty("key").GetString()!, "nova.project.json", "/groups") };
        case "texture":
            var image = SourceTexture.Decode("memory.png", request.GetProperty("png").GetBytesFromBase64());
            return new { width = image.Width, height = image.Height, rgba = image.Rgba.ToArray() };
        default:
            throw new InvalidDataException();
    }
}

while (Console.ReadLine() is string command)
{
    try { Console.WriteLine(JsonSerializer.Serialize(Run(JsonElement.Parse(command)))); }
    catch (AssetFault fault)
    {
        Console.WriteLine(JsonSerializer.Serialize(new {
            error = fault.Code, file = fault.File, path = fault.Path, offset = fault.Offset, reads = store.Reads
        }));
    }
}
