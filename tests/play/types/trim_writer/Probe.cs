// PLTYPE-03 / PLEDIT-04. No reflection defaults, preservation hints or source files.
using System;
using System.IO;
using System.Security.Cryptography;
using System.Text.Json;
using Nova.Assets;

AppContext.SetSwitch("System.Text.Json.JsonSerializer.IsReflectionEnabledByDefault", false);

static (PackReader Reader, AssetGraph Graph) Load(string name, bool complete)
{
    string directory = Path.Combine(name, "delivery");
    var digest = SHA256.HashData(File.ReadAllBytes(Path.Combine(directory, "catalog.json")));
    var reader = PackReader.Open(directory, Convert.ToHexStringLower(digest), new string('a', 64));
    var files = complete ? reader.Complete() : reader.Startup();
    string stage = complete ? "complete" : "startup";
    foreach (string filename in new[] { "nova.project.json", "assets.ids.json" })
    {
        byte[] expected = File.ReadAllBytes(Path.Combine(name, stage, filename));
        if (!files[filename].Span.SequenceEqual(expected))
            throw new InvalidDataException($"{name}/{stage}/{filename} changed bytes");
    }
    var declarations = JsonElement.Parse(files["nova.project.json"].Span).GetProperty("declarations");
    var graph = new AssetGraph(files, new FieldCatalog(files["types.json"], declarations));
    reader.CheckGraph(graph);
    reader.Verify();
    return (reader, graph);
}

static void Reject(PackReader reader, AssetGraph other, string path)
{
    try { reader.CheckGraph(other); }
    catch (AssetFault error) when (error.Code == "pack_graph_mismatch" &&
                                   error.File == "catalog.json" && error.Path == path) { return; }
    throw new InvalidDataException($"Accepted foreign graph at {path}");
}

foreach (bool complete in new[] { false, true })
{
    var original = Load("A", complete);
    var redirects = Load("redirects", complete);
    var image = Load("image", complete);
    var order = Load("order", complete);
    Load("keyless", complete);
    Load("only", complete);
    if (redirects.Graph.Identities.ResolveKey("game:classic", "test", "") != "c300000000000012")
        throw new InvalidDataException("Lost redirect chain");
    Reject(original.Reader, redirects.Graph, "/assets");
    Reject(redirects.Reader, original.Graph, "/assets");
    Reject(original.Reader, image.Graph, "/assets/c300000000000012/image");
    Reject(image.Reader, original.Graph, "/assets/c300000000000012/image");
    if (complete)
    {
        Reject(original.Reader, order.Graph, "/groups");
        Reject(order.Reader, original.Graph, "/groups");
    }
    else
    {
        // Only the order of the as-yet-unread group changed.
        original.Reader.CheckGraph(order.Graph);
        order.Reader.CheckGraph(original.Graph);
    }
    original.Reader.CheckGraph(original.Graph);
    original.Reader.Verify();
}
Console.WriteLine("PASS 24 byte comparisons, 10 mixed graph rejections, 2 equivalent startup graphs");
