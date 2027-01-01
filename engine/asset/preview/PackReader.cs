using System;
using System.Buffers;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;
using Nova.Declarations;

namespace Nova.Assets;

/// <summary>One pinned delivery candidate. The caller validates the resulting graph
/// and verifies the acquired files before handing a snapshot to the game.</summary>
public sealed class PackReader
{
    private const string Index = "catalog.json", First = "startup", Later = "onDemand";
    private const int Header = 40, MetadataLimit = 32 << 20, SourceLimit = 1 << 30, FileLimit = 128 << 20;
    private sealed record Block(string Path, string Name, int Offset, int Size, string Digest);
    private sealed record Package(string Name, int Size, string Digest, List<Block> Blocks);
    private sealed record Entry(string Guid, string Kind, string? Key, string[] Aliases, string[] Locals,
                                string[] Dependencies, string Group, string Document);
    private readonly string directory;
    private readonly List<string> reads = new();
    private readonly Dictionary<string, Entry> assets = new(StringComparer.Ordinal);
    private readonly Dictionary<string, Package> packs = new(StringComparer.Ordinal);
    private string[] startup = [], onDemand = [];
    private string ns = "", binding = "";
    private IReadOnlyDictionary<string, ReadOnlyMemory<byte>>? first, full;
    public string ContentRevision { get; }
    public IReadOnlyList<string> Reads => reads.AsReadOnly();

    private PackReader(string path, string revision)
    {
        directory = path;
        ContentRevision = revision;
    }

    public static PackReader Open(string path, string expectedDigest, string buildId, string target = "windows", uint abi = 1)
    {
        if (string.IsNullOrWhiteSpace(path)) throw new AssetFault("invalid_path", Index);
        var reader = new PackReader(Path.GetFullPath(path), expectedDigest);
        try
        {
            reader.LoadCatalog(reader.ReadCatalog(), buildId, target, abi);
            return reader;
        }
        catch (AssetFault error)
        {
            error.Data["reads"] = reader.reads.ToArray();
            throw;
        }
    }

    private static AssetFault Invalid(string path = "") => new("invalid_catalog", Index, path);
    private static void Require(bool condition, string path)
    {
        if (!condition) throw new AssetFault("incompatible_catalog", Index, path);
    }

    private static void Shape(JsonElement row, string path, params string[] names)
    {
        if (row.ValueKind != JsonValueKind.Object || row.EnumerateObject().Count() != names.Length ||
            names.Any(name => !row.TryGetProperty(name, out _))) throw Invalid(path);
    }

    private static string Text(JsonElement row, string name, string path = "") =>
        row.GetProperty(name).ValueKind == JsonValueKind.String
            ? row.GetProperty(name).GetString()! : throw Invalid(path + "/" + name);

    private static uint Number(JsonElement row, string name, string path = "")
    {
        var item = row.GetProperty(name);
        if (item.ValueKind != JsonValueKind.Number || !item.TryGetUInt32(out uint value))
            throw Invalid(path + "/" + name);
        return value;
    }

    private static bool Hex(string? value, int length) => value != null && value.Length == length &&
        value.Any(c => c != '0') && value.All(c => c is >= 'a' and <= 'f' or >= '0' and <= '9');

    private static string Hash(JsonElement row, string path)
    {
        string hash = Text(row, "sha256", path);
        return Hex(hash, 64) ? hash : throw Invalid(path + "/sha256");
    }

    private static string[] Vector(JsonElement row, string name, string path, bool sorted = true)
    {
        var array = row.GetProperty(name);
        if (array.ValueKind != JsonValueKind.Array) throw Invalid(path + "/" + name);
        var seen = new HashSet<string>(StringComparer.Ordinal);
        var list = new List<string>();
        foreach (var item in array.EnumerateArray())
        {
            if (item.ValueKind != JsonValueKind.String || item.GetString() is not string value ||
                !seen.Add(value) || sorted && list.Count > 0 && string.CompareOrdinal(list[^1], value) >= 0)
                throw Invalid(path + "/" + name);
            list.Add(value);
        }
        return list.ToArray();
    }

    // Catalog keys are sorted ASCII, with compact integer/string encodings.
    // The projection excluding the final pack digests and binding is what
    // both group headers commit to, including all block hashes.
    private static byte[] Canonical(JsonElement root, bool omitPacks)
    {
        using var stream = new MemoryStream();
        using var writer = new Utf8JsonWriter(stream);
        void Emit(JsonElement row)
        {
            if (row.ValueKind == JsonValueKind.Object)
            {
                writer.WriteStartObject();
                foreach (var p in row.EnumerateObject().OrderBy(p => p.Name, StringComparer.Ordinal))
                {
                    if (omitPacks && writer.CurrentDepth == 1 && p.Name is "binding" or "packs") continue;
                    writer.WritePropertyName(p.Name);
                    Emit(p.Value);
                }
                writer.WriteEndObject();
            }
            else if (row.ValueKind == JsonValueKind.Array)
            {
                writer.WriteStartArray();
                foreach (var item in row.EnumerateArray()) Emit(item);
                writer.WriteEndArray();
            }
            else row.WriteTo(writer);
        }
        Emit(root);
        writer.Flush();
        return stream.ToArray();
    }

    private static string Digest(ReadOnlySpan<byte> data) => Convert.ToHexStringLower(SHA256.HashData(data));

    private void LoadCatalog(byte[] raw, string build, string target, uint abi)
    {
        try
        {
            JsonElement doc = SourceJson.Read(Index, raw);
            Shape(doc, "", "schema", "version", "target", "profile", "abi", "buildId", "namespace", "binding",
                  "declarations", "groups", "packs", "assets");
            Require(Text(doc, "schema") == "nova.ref.delivery", "/schema");
            Require(Number(doc, "version") == 1, "/version");
            Require(target == "windows" && Text(doc, "target") == target, "/target");
            Require(Text(doc, "profile") == "shipping", "/profile");
            Require(abi != 0 && Number(doc, "abi") == abi, "/abi");
            Require(Hex(build, 64) && Text(doc, "buildId") == build, "/buildId");
            JsonElement declarations = doc.GetProperty("declarations");
            Shape(declarations, "/declarations", "version", "offset", "size", "sha256");
            Require(Number(declarations, "version", "/declarations") == Catalog.Version, "/declarations/version");
            Require(Hash(declarations, "/declarations") == Catalog.Digest, "/declarations/sha256");
            ns = Text(doc, "namespace");
            if (!Regex.IsMatch(ns, @"\A[a-z0-9_-]+\z")) throw Invalid("/namespace");
            binding = Text(doc, "binding");
            if (!Hex(binding, 64) || binding != Digest(Canonical(doc, true))) throw Invalid("/binding");
            if (!raw.AsSpan().SequenceEqual(Canonical(doc, false))) throw Invalid();
            IndexAssets(doc.GetProperty("assets"));
            IndexGroups(doc.GetProperty("groups"));
            IndexPackages(doc.GetProperty("packs"), declarations, doc.GetProperty("assets"));
        }
        catch (AssetFault error)
        {
            var reported = error.Code is "invalid_catalog" or "incompatible_catalog" ? error :
                new AssetFault("invalid_catalog", Index, error.Path, error.Offset);
            throw SourceJson.Locate(reported, new Dictionary<string, ReadOnlyMemory<byte>> { [Index] = raw });
        }
    }

    private void IndexAssets(JsonElement rows)
    {
        if (rows.ValueKind != JsonValueKind.Object) throw Invalid("/assets");
        var names = new HashSet<string>(StringComparer.Ordinal);
        foreach (var pair in rows.EnumerateObject())
        {
            string guid = pair.Name;
            if (!Hex(guid, 16) || assets.Count >= 16384) throw Invalid("/assets");
            string path = "/assets/" + guid;
            var item = pair.Value;
            bool texture = item.ValueKind == JsonValueKind.Object && item.TryGetProperty("image", out _);
            if (texture)
                Shape(item, path, "type", "key", "aliases", "locals", "dependencies", "pack", "document", "image");
            else
                Shape(item, path, "type", "key", "aliases", "locals", "dependencies", "pack", "document");
            string kind = Text(item, "type", path);
            if (kind is not ("Texture" or "Prefab" or "Scene" or "Data" or "UI" or "VFX") ||
                texture != (kind == "Texture")) throw Invalid(path + "/type");
            string group = Text(item, "pack", path);
            if (group is not (First or Later)) throw Invalid(path + "/pack");
            string? key = item.GetProperty("key").ValueKind == JsonValueKind.Null ? null : Text(item, "key", path);
            var aliases = Vector(item, "aliases", path);
            if (key == null && aliases.Length != 0) throw Invalid(path + "/aliases");
            foreach (string name in key == null ? aliases : aliases.Append(key))
                if (!Regex.IsMatch(name, @"\A[a-z0-9_-]+:[a-z0-9_-]+(?:/[a-z0-9_-]+)*\z") || !names.Add(name))
                    throw Invalid(path + "/key");
            var locals = Vector(item, "locals", path);
            foreach (string id in locals)
                if (id.Length is < 1 or > 20 || id[0] == '0' || !id.All(char.IsAsciiDigit) ||
                    !ulong.TryParse(id, NumberStyles.None, CultureInfo.InvariantCulture, out _))
                    throw Invalid(path + "/locals");
            var deps = Vector(item, "dependencies", path);
            if (deps.Any(id => !Hex(id, 16))) throw Invalid(path + "/dependencies");
            string document = "assets/" + guid + (texture ? ".png.meta" : ".json");
            assets.Add(guid, new Entry(guid, kind, key, aliases, locals, deps, group, document));
        }
    }

    private void IndexGroups(JsonElement groups)
    {
        Shape(groups, "/groups", First, Later);
        startup = Vector(groups, First, "/groups", false);
        onDemand = Vector(groups, Later, "/groups", false);
        if (startup.Length == 0) throw Invalid("/groups/startup");
        var included = new HashSet<string>(StringComparer.Ordinal);
        void Visit(string group, string[] roots)
        {
            if (roots.Any(id => !assets.TryGetValue(id, out var asset) || asset.Key == null))
                throw Invalid("/groups/" + group);
            var pending = new Stack<string>(roots);
            while (pending.TryPop(out string? guid))
            {
                if (!included.Add(guid)) continue;
                Entry item = assets[guid];
                if (item.Group != group) throw Invalid("/assets/" + guid + "/pack");
                foreach (string dep in item.Dependencies)
                {
                    if (!assets.ContainsKey(dep)) throw Invalid("/assets/" + guid + "/dependencies");
                    pending.Push(dep);
                }
            }
        }
        Visit(First, startup);
        Visit(Later, onDemand);
        if (included.Count != assets.Count) throw Invalid("/assets");
    }

    private void IndexPackages(JsonElement list, JsonElement declarations, JsonElement rows)
    {
        bool split = assets.Values.Any(item => item.Group == Later);
        string[] groups = split ? [First, Later] : [First];
        Shape(list, "/packs", groups);
        int source = SourceLimit, metadata = MetadataLimit;
        foreach (string group in groups)
        {
            string at = "/packs/" + group;
            JsonElement info = list.GetProperty(group);
            Shape(info, at, "size", "sha256");
            var blocks = new List<Block>();
            int position = Header;
            void Append(JsonElement field, string name, string path, bool meta)
            {
                if (name != "types.json") Shape(field, path, "offset", "size", "sha256");
                if (Number(field, "offset", path) != position) throw Invalid(path + "/offset");
                uint size = Number(field, "size", path);
                if (size is 0 or > FileLimit || size > (meta ? metadata : source))
                    throw Invalid(path + "/size");
                if (meta) metadata -= (int)size;
                else source -= (int)size;
                blocks.Add(new Block(path, name, position, (int)size, Hash(field, path)));
                position += (int)size;
            }
            if (group == First) Append(declarations, "types.json", "/declarations", true);
            foreach (var row in rows.EnumerateObject())
            {
                var asset = assets[row.Name];
                if (asset.Group != group) continue;
                string prefix = "/assets/" + row.Name;
                bool texture = asset.Kind == "Texture";
                Append(row.Value.GetProperty("document"), asset.Document, prefix + "/document", texture);
                if (texture) Append(row.Value.GetProperty("image"), asset.Document[..^5], prefix + "/image", false);
            }
            if (position != Number(info, "size", at)) throw Invalid(at + "/size");
            packs.Add(group, new Package(group + ".pack", position, Hash(info, at), blocks));
        }
    }

    // Only these fixed catalog and group names are ever opened on disk. No
    // JSON field or in-memory asset name becomes an operating system path.
    private FileStream OpenFile(string name)
    {
        try
        {
            for (var dir = new DirectoryInfo(directory); dir != null; dir = dir.Parent)
            {
                if (!dir.Exists) throw new DirectoryNotFoundException();
                if (dir.Attributes.HasFlag(FileAttributes.ReparsePoint)) throw new AssetFault("invalid_path", name);
            }
            string path = Path.Combine(directory, name);
            if ((File.GetAttributes(path) & (FileAttributes.Directory | FileAttributes.ReparsePoint | FileAttributes.Device)) != 0)
                throw new AssetFault("invalid_path", name);
            var stream = File.Open(path, FileMode.Open, FileAccess.Read, FileShare.Read);
            reads.Add(name);
            return stream;
        }
        catch (Exception e) when (e is FileNotFoundException or DirectoryNotFoundException)
        {
            throw new AssetFault(name == Index ? "missing_catalog" : "missing_pack", name);
        }
        catch (Exception e) when (e is UnauthorizedAccessException or IOException)
        {
            throw new AssetFault("pack_io", name);
        }
    }

    private byte[] ReadCatalog()
    {
        try
        {
            using var file = OpenFile(Index);
            if (file.Length is <= 0 or > MetadataLimit) throw Invalid();
            var raw = new byte[file.Length];
            file.ReadExactly(raw);
            if (file.ReadByte() != -1 || !Hex(ContentRevision, 64) || Digest(raw) != ContentRevision)
                throw new AssetFault("delivery_digest_mismatch", Index);
            return raw;
        }
        catch (IOException) { throw new AssetFault("pack_io", Index); }
    }

    private void ReadGroup(string group, Dictionary<string, ReadOnlyMemory<byte>>? destination)
    {
        Package pack = packs[group];
        string at = "/packs/" + group;
        try
        {
            using var file = OpenFile(pack.Name);
            Span<byte> header = stackalloc byte[Header];
            if (file.Length < header.Length) throw new AssetFault("pack_length", pack.Name, at + "/size");
            file.ReadExactly(header);
            if (!header[..8].SequenceEqual(group == First ? "RFP1\u0001\0\0\0"u8 : "RFP1\u0002\0\0\0"u8))
                throw new AssetFault("pack_header", pack.Name, at);
            if (!header[8..].SequenceEqual(Convert.FromHexString(binding)))
                throw new AssetFault("pack_binding", pack.Name, "/binding", 8);
            if (file.Length != pack.Size) throw new AssetFault("pack_length", pack.Name, at + "/size");
            using var whole = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
            whole.AppendData(header);
            foreach (Block block in pack.Blocks)
            {
                byte[] bytes = new byte[block.Size];
                file.ReadExactly(bytes);
                if (Digest(bytes) != block.Digest)
                    throw new AssetFault("pack_block_digest", pack.Name, block.Path, block.Offset);
                whole.AppendData(bytes);
                destination?.Add(block.Name, bytes);
            }
            if (file.ReadByte() != -1 || Convert.ToHexStringLower(whole.GetHashAndReset()) != pack.Digest)
                throw new AssetFault("pack_digest", pack.Name, at + "/sha256");
        }
        catch (EndOfStreamException) { throw new AssetFault("pack_length", pack.Name, at + "/size"); }
        catch (IOException) { throw new AssetFault("pack_io", pack.Name, at); }
    }

    private ReadOnlyMemory<byte> Manifest(bool complete)
    {
        var buffer = new ArrayBufferWriter<byte>();
        using var writer = new Utf8JsonWriter(buffer);
        writer.WriteStartObject();
        writer.WriteString("namespace", ns);
        writer.WriteStartArray("assetRoots");
        writer.WriteStringValue("assets");
        writer.WriteEndArray();
        writer.WriteStartArray("identityFiles");
        writer.WriteStringValue("assets.ids.json");
        writer.WriteEndArray();
        writer.WriteStartObject("declarations");
        writer.WriteString("path", "types.json");
        writer.WriteNumber("version", Catalog.Version);
        writer.WriteString("sha256", Catalog.Digest);
        writer.WriteEndObject();
        writer.WriteStartObject("groups");
        writer.WriteStartArray(First);
        foreach (string id in startup) writer.WriteStringValue(assets[id].Key);
        writer.WriteEndArray();
        writer.WriteStartArray(Later);
        if (complete)
            foreach (string id in onDemand) writer.WriteStringValue(assets[id].Key);
        writer.WriteEndArray();
        writer.WriteEndObject();
        writer.WriteEndObject();
        writer.Flush();
        return buffer.WrittenMemory;
    }

    private IReadOnlyDictionary<string, ReadOnlyMemory<byte>> Materialize(bool complete)
    {
        var files = new Dictionary<string, ReadOnlyMemory<byte>>(StringComparer.Ordinal);
        if (complete)
        {
            foreach (var (file, bytes) in Startup()) files.Add(file, bytes);
            if (packs.ContainsKey(Later)) ReadGroup(Later, files);
        }
        else ReadGroup(First, files);

        // The shared graph consumes logical names. Project only the active
        // identities and aliases from this delivery, with no authoring paths,
        // retired identifiers, tool configuration or source lookups.
        // Spell out the wire format so full trimming needs no anonymous type metadata.
        var ledger = new ArrayBufferWriter<byte>();
        using var writer = new Utf8JsonWriter(ledger);
        writer.WriteStartObject();
        writer.WriteStartArray("events");
        int metadata = files["types.json"].Length;
        foreach (Entry entry in assets.Values)
        {
            if (!complete && entry.Group != First) continue;
            if (entry.Kind == "Texture")
            {
                string file = entry.Document[..^5];
                if (!complete || entry.Group == Later)
                    SourceStore.ValidateImage(file, files[file], files[entry.Document]);
                metadata += files[entry.Document].Length;
            }
            string? initial = entry.Aliases.FirstOrDefault() ?? entry.Key;
            writer.WriteStartObject();
            writer.WriteString("allocate", entry.Guid);
            if (initial != null) writer.WriteString("key", initial);
            writer.WriteStartArray("locals");
            foreach (string id in entry.Locals) writer.WriteStringValue(id);
            writer.WriteEndArray();
            writer.WriteEndObject();
            for (int i = 0; i < entry.Aliases.Length; ++i)
            {
                string? next = i + 1 == entry.Aliases.Length ? entry.Key : entry.Aliases[i + 1];
                writer.WriteStartObject();
                writer.WriteString("rename", entry.Guid);
                writer.WriteString("old", entry.Aliases[i]);
                writer.WriteString("new", next);
                writer.WriteBoolean("redirect", true);
                writer.WriteEndObject();
            }
        }
        writer.WriteEndArray();
        writer.WriteEndObject();
        writer.Flush();
        files["nova.project.json"] = Manifest(complete);
        files["assets.ids.json"] = ledger.WrittenMemory;
        if (metadata + files["nova.project.json"].Length + files["assets.ids.json"].Length > MetadataLimit)
            throw new AssetFault("metadata_budget", Index);
        return new ReadOnlyDictionary<string, ReadOnlyMemory<byte>>(files);
    }

    public IReadOnlyDictionary<string, ReadOnlyMemory<byte>> Startup() => first ??= Materialize(false);
    public IReadOnlyDictionary<string, ReadOnlyMemory<byte>> Complete() => full ??= Materialize(true);

    public void CheckGraph(AssetGraph graph)
    {
        var current = full ?? first ?? throw new AssetFault("missing_pack", packs[First].Name);
        int count = 0;
        foreach (var entry in assets.Values)
        {
            if (full == null && entry.Group != First) continue;
            ++count;
            string path = "/assets/" + entry.Guid;
            if (!graph.Assets.TryGetValue(entry.Guid, out var asset) ||
                graph.Identities.Paths[entry.Guid] != entry.Document || asset.GetProperty("type").GetString() != entry.Kind ||
                !Encoding.UTF8.GetBytes(asset.GetRawText()).AsSpan().SequenceEqual(current[entry.Document].Span.Trim(" \t\r\n"u8)))
                throw new AssetFault("pack_graph_mismatch", Index, path + "/document");
            if (!entry.Dependencies.SequenceEqual(graph.Dependencies[entry.Guid].Order(StringComparer.Ordinal)))
                throw new AssetFault("pack_graph_mismatch", Index, path + "/dependencies");
        }
        if (count != graph.Assets.Count) throw new AssetFault("pack_graph_mismatch", Index, "/assets");
        // Identical asset documents can still hide different redirects, group
        // order or image bytes. Compare the same projection the graph decoded.
        if (graph.ManifestDigest != Digest(current["nova.project.json"].Span))
            throw new AssetFault("pack_graph_mismatch", Index, "/groups");
        if (graph.LedgerDigest != Digest(current["assets.ids.json"].Span))
            throw new AssetFault("pack_graph_mismatch", Index, "/assets");
        foreach (var (group, pack) in packs)
        {
            if (full == null && group != First) continue;
            foreach (Block block in pack.Blocks)
                if (block.Name.EndsWith(".png", StringComparison.Ordinal) &&
                    (!graph.ImageDigests.TryGetValue(block.Name, out string? digest) || digest != block.Digest))
                    throw new AssetFault("pack_graph_mismatch", Index, block.Path);
        }
    }

    public void Verify()
    {
        ReadCatalog();
        if (first != null) ReadGroup(First, null);
        if (full != null && packs.ContainsKey(Later)) ReadGroup(Later, null);
    }
}
