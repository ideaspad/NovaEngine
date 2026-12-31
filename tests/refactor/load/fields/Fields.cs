#nullable enable
using System;
using System.Collections.Generic;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using Nova.Assets;
using Nova.Declarations;

// Run independently of Python and any generator. The harness compares these
// results against the same input bytes in the data-only Python catalog.
internal static class Fields
{
    private const string FileName = "assets/sample.json";

    private static JsonElement Manifest(string sha256, uint version) =>
        JsonSerializer.SerializeToElement(new { path = "types.json", sha256, version });

    private static void Reject(byte[] raw, JsonElement manifest, string code)
    {
        try { _ = new FieldCatalog(raw, manifest); }
        catch (AssetFault fault) when (fault.Code == code) { return; }
        throw new Exception($"Missing admission failure {code}");
    }

    private static object Read(FieldCatalog catalog, JsonElement item)
    {
        if (item.TryGetProperty("measure", out var key))
        {
            var raw = Encoding.UTF8.GetBytes(item.GetProperty("source").GetString()!);
            var root = SourceJson.Read(FileName, raw);
            new AssetReader(FileName, catalog).Read(root);
            var layout = root.GetProperty("children")[0].GetProperty("layout");
            float measure = LayoutMeasure.Read(layout, key.GetString()!, FileName, "/children/0/layout");
            return BitConverter.SingleToUInt32Bits(measure).ToString("x8");
        }
        string type = item.GetProperty("type").GetString()!;
        string? source = item.GetProperty("source").GetString();
        string? name = item.GetProperty("override").GetString();
        IReadOnlyDictionary<string, FieldValue> fields;
        using (var doc = source is null ? null : JsonDocument.Parse(source))
        {
            if (name is null)
                fields = catalog.Validate(type, doc?.RootElement ?? default, FileName, "/fields",
                                          item.GetProperty("partial").GetBoolean());
            else
            {
                string id = catalog.StableId(type, name, FileName, "/overrides/0/field");
                FieldValue field = catalog.Override(type, name, doc!.RootElement, FileName, "/overrides/0/value");
                fields = new Dictionary<string, FieldValue> { [id] = field };
            }
        }
        // Values must remain usable after the source document was disposed.
        var result = new Dictionary<string, object>();
        foreach (var (id, row) in fields)
        {
            if (id != row.StableId) throw new Exception("Stable ID did not match its returned row");
            object runtime = row.Runtime is float f ? BitConverter.SingleToUInt32Bits(f).ToString("x8") : row.Runtime;
            result.Add(id, new { row.TypeGuid, row.Name, row.SourceName, row.Supplied,
                                 source = row.Value.GetRawText(), runtime });
        }
        return result;
    }

    public static void Main(string[] args)
    {
        byte[] raw = File.ReadAllBytes(args[0]);
        JsonElement manifest = Manifest(Catalog.Digest, Catalog.Version);
        Reject(raw, Manifest(Catalog.Digest, 0), "catalog_version_mismatch");
        Reject(raw, Manifest(new string('0', 64), Catalog.Version), "catalog_digest_mismatch");
        var catalog = new FieldCatalog(raw, manifest);
        if (catalog.Version != Catalog.Version || catalog.Digest != Catalog.Digest)
            throw new Exception("Wrong catalog");
        raw[0] ^= 1;
        Reject(raw, manifest, "catalog_digest_mismatch");
        Reject(raw, Manifest(Convert.ToHexStringLower(SHA256.HashData(raw)), Catalog.Version), "catalog_digest_mismatch");
        foreach (var line in File.ReadLines(args[1]))
        {
            object result;
            try { result = Read(catalog, JsonElement.Parse(line)); }
            catch (AssetFault fault) when (fault.File == FileName)
            {
                result = new { fault.Code, fault.Path };
            }
            Console.WriteLine(JsonSerializer.Serialize(result));
        }
    }
}
