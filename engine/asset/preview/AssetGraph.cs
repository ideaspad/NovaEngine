using System;
using System.Collections.Generic;
using System.Linq;
using System.Numerics;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace Nova.Assets;

public sealed record EffectiveValue(string TypeGuid, string StableId, string Layer, string File, string Path,
    JsonElement Value, object Runtime, string? Target, IReadOnlyList<string> Chain)
{
    // Distinct placements of a shared template have identical GUID chains.
    public IReadOnlyList<string> Placements { get; init; } = [];
}

/// <summary>One fully checked source graph. No filesystem, build or runtime instance state.</summary>
public sealed class AssetGraph
{
    private const string Manifest = "nova.project.json", Ledger = "assets.ids.json";
    private readonly FieldCatalog catalog;
    private readonly Dictionary<string, AssetReader> definitions = [];
    private readonly Dictionary<(string Guid, string Local), string> placed = [];
    private readonly Dictionary<(string Guid, string Path), string> targets = [];
    private readonly record struct Address(string Placements, string Node, string Component, string Field);
    private readonly Dictionary<string, Dictionary<Address, (FieldValue Value, string Path)>> overrides = [];

    public SourceIdentity Identities { get; }
    public IReadOnlyDictionary<string, JsonElement> Assets { get; }
    public IReadOnlyDictionary<string, IReadOnlyList<string>> Dependencies { get; }
    public IReadOnlyDictionary<(string Guid, string Path), string> Targets { get; }
    public IReadOnlyList<string> Order { get; }
    public IReadOnlyDictionary<string, IReadOnlyList<string>> EmitterOrder { get; }

#if NOVA_PACK_ONLY
    // CheckGraph also binds inputs that are not exposed as graph documents.
    // A different alias history, root order or image can change consumption
    // even when all structured definition bytes are identical.
    internal string ManifestDigest { get; }
    internal string LedgerDigest { get; }
    internal IReadOnlyDictionary<string, string> ImageDigests { get; }
#endif

#if !NOVA_PACK_ONLY
    public AssetGraph(IReadOnlyDictionary<string, ReadOnlyMemory<byte>> files, FieldCatalog catalog)
        : this(files, catalog, null) { }

    internal AssetGraph(IReadOnlyDictionary<string, ReadOnlyMemory<byte>> files, FieldCatalog catalog,
                        Action<string>? decoded)
#else
    public AssetGraph(IReadOnlyDictionary<string, ReadOnlyMemory<byte>> files, FieldCatalog catalog)
#endif
    {
        this.catalog = catalog;
        try
        {
            var (project, roots, types) = Project(files, catalog);
            var docs = new Dictionary<string, JsonElement> { [Ledger] = SourceJson.Read(Ledger, Require(files, Ledger)) };
            var readers = new Dictionary<string, AssetReader>();
            var names = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var file in files.Keys.Order(StringComparer.Ordinal))
            {
                SourceStore.CheckName(file);
                if (!names.Add(file)) throw new AssetFault("duplicate_path", file);
                if (file is Manifest or Ledger || file == types) continue;
                if (!roots.Any(prefix => file.StartsWith(prefix, StringComparison.Ordinal)))
                    throw new AssetFault("invalid_path", file);
                if (file.EndsWith(".png", StringComparison.Ordinal))
                {
                    Require(files, file + ".meta");
                    continue;
                }
                bool meta = file.EndsWith(".png.meta", StringComparison.Ordinal);
                if (meta) Require(files, file[..^5]);
                else if (!file.EndsWith(".json", StringComparison.Ordinal)) throw new AssetFault("invalid_path", file);
#if !NOVA_PACK_ONLY
                if (!meta) decoded?.Invoke(file);
#endif
                var doc = SourceJson.Read(file, files[file]);
                docs.Add(file, doc);
                if (!meta)
                {
                    var reader = new AssetReader(file, catalog);
                    reader.Read(doc);
                    readers.Add(file, reader);
                }
            }
            Identities = new SourceIdentity(docs, project.GetProperty("namespace").GetString()!);
            Assets = Identities.Paths.ToDictionary(p => p.Key, p => docs[p.Value]).AsReadOnly();
            foreach (var (guid, file) in Identities.Paths)
                if (readers.TryGetValue(file, out var reader)) definitions.Add(guid, reader);
            CheckGroups(project);
            var edges = Edges();
            Order = Sort(edges, "asset_cycle");
            Dependencies = edges.ToDictionary(pair => pair.Key, pair => (IReadOnlyList<string>)
                pair.Value.Select(edge => edge.Target).Distinct().ToList().AsReadOnly()).AsReadOnly();
            Targets = targets.AsReadOnly();
            EmitterOrder = definitions.Where(p => p.Value.Emitters.Count > 0)
                .ToDictionary(p => p.Key, p => Sort(p.Value.Emitters, "emitter_cycle")).AsReadOnly();
            foreach (var (guid, definition) in definitions)
                foreach (var row in definition.Overrides) Bind(guid, row);
#if NOVA_PACK_ONLY
            static string Digest(ReadOnlyMemory<byte> data) => Convert.ToHexStringLower(SHA256.HashData(data.Span));
            ManifestDigest = Digest(files[Manifest]);
            LedgerDigest = Digest(files[Ledger]);
            ImageDigests = files.Where(p => p.Key.EndsWith(".png", StringComparison.Ordinal))
                .ToDictionary(p => p.Key, p => Digest(p.Value), StringComparer.Ordinal).AsReadOnly();
#endif
        }
        catch (AssetFault error) { throw SourceJson.Locate(error, files); }
    }

#if !NOVA_PACK_ONLY
    // Unchanged byte buffers are owned by the earlier, fully checked graph.
    // Replacing a definition is safe only while the project pins, membership,
    // identity ledger and cross-definition bindings all remain valid.
    internal AssetGraph? UpdateValues(IReadOnlyDictionary<string, ReadOnlyMemory<byte>> files,
                                      IReadOnlyList<string> changed, Action<string> decoded)
    {
        if (changed.Count == 0) return this;
        var updates = new Dictionary<string, (JsonElement Doc, AssetReader Reader)>();
        try
        {
            foreach (string file in changed)
            {
                if (!file.EndsWith(".json", StringComparison.Ordinal)) return null;
                decoded(file);
                var doc = SourceJson.Read(file, files[file]);
                if (!doc.TryGetProperty("guid", out var id) || id.ValueKind != JsonValueKind.String ||
                    !definitions.TryGetValue(id.GetString()!, out var previous) || previous.File != file) return null;
                string guid = id.GetString()!;
                var old = Assets[guid];
                if (!doc.TryGetProperty("type", out var kind) || !JsonElement.DeepEquals(kind, old.GetProperty("type")) ||
                    doc.TryGetProperty("key", out var key) != old.TryGetProperty("key", out var oldKey) ||
                    key.ValueKind != JsonValueKind.Undefined && !JsonElement.DeepEquals(key, oldKey)) return null;
                var reader = new AssetReader(file, catalog);
                reader.Read(doc);
                if (!reader.SameBindings(previous)) return null;
                updates.Add(guid, (doc, reader));
            }
            return new AssetGraph(this, updates);
        }
        catch (AssetFault error) { throw SourceJson.Locate(error, files); }
    }

    private AssetGraph(AssetGraph source, Dictionary<string, (JsonElement Doc, AssetReader Reader)> updates)
    {
        catalog = source.catalog;
        Identities = source.Identities;
        placed = source.placed;
        targets = source.targets;
        Targets = source.Targets;
        Order = source.Order;
        Dependencies = source.Dependencies;
        EmitterOrder = source.EmitterOrder;
        // Copy only the tables that change. Remove each changed owner's map
        // before Bind so a failed overlay cannot modify a published snapshot.
        var assets = new Dictionary<string, JsonElement>(source.Assets);
        definitions = new(source.definitions);
        overrides = new(source.overrides);
        foreach (var (guid, update) in updates)
        {
            assets[guid] = update.Doc;
            definitions[guid] = update.Reader;
            overrides.Remove(guid);
        }
        Assets = assets.AsReadOnly();
        foreach (var (guid, update) in updates)
            foreach (var row in update.Reader.Overrides) Bind(guid, row);
    }
#endif

    private static ReadOnlyMemory<byte> Require(IReadOnlyDictionary<string, ReadOnlyMemory<byte>> files, string key)
        => files.TryGetValue(key, out var raw) ? raw : throw new AssetFault("missing_input", key);

    private static (JsonElement, List<string>, string) Project(
        IReadOnlyDictionary<string, ReadOnlyMemory<byte>> files, FieldCatalog catalog)
    {
        var doc = SourceJson.Read(Manifest, Require(files, Manifest));
        AssetReader.Shape(doc, Manifest, "", ["namespace", "assetRoots", "identityFiles", "declarations"],
            "groups", "application", "host", "modules", "metadata");
        var ns = doc.GetProperty("namespace");
        if (ns.ValueKind != JsonValueKind.String || !Regex.IsMatch(ns.GetString()!, @"\A[a-z0-9_-]+\z"))
            throw new AssetFault("invalid_namespace", Manifest, "/namespace");
        var ledger = doc.GetProperty("identityFiles");
        if (ledger.ValueKind != JsonValueKind.Array || ledger.GetArrayLength() != 1
            || ledger[0].ValueKind != JsonValueKind.String || !ledger[0].ValueEquals(Ledger))
            throw new AssetFault("invalid_project", Manifest, "/identityFiles");

        var decl = doc.GetProperty("declarations");
        AssetReader.Shape(decl, Manifest, "/declarations", ["path", "version", "sha256"]);
        var path = decl.GetProperty("path");
        if (path.ValueKind != JsonValueKind.String || path.GetString() is not string types
            || !types.EndsWith(".json", StringComparison.Ordinal) || types is Ledger or Manifest)
            throw new AssetFault("invalid_path", Manifest, "/declarations/path");
        SourceStore.CheckName(types);
        var ver = decl.GetProperty("version");
        if (ver.ValueKind != JsonValueKind.Number || !ver.TryGetUInt32(out uint version) || version != catalog.Version)
            throw new AssetFault("catalog_version_mismatch", Manifest, "/declarations/version");
        var digest = decl.GetProperty("sha256");
        if (digest.ValueKind != JsonValueKind.String || digest.GetString() != catalog.Digest)
            throw new AssetFault("catalog_digest_mismatch", Manifest, "/declarations/sha256");
        if (Convert.ToHexStringLower(SHA256.HashData(Require(files, types).Span)) != catalog.Digest)
            throw new AssetFault("catalog_digest_mismatch", types);

        var roots = doc.GetProperty("assetRoots");
        if (roots.ValueKind != JsonValueKind.Array || roots.GetArrayLength() == 0)
            throw new AssetFault("invalid_project", Manifest, "/assetRoots");
        var prefixes = new List<string>();
        foreach (var item in roots.EnumerateArray())
        {
            string at = "/assetRoots/" + prefixes.Count;
            if (item.ValueKind != JsonValueKind.String) throw new AssetFault("invalid_path", Manifest, at);
            string root = item.GetString()!;
            SourceStore.CheckName(root);
            string prefix = root + "/";
            const StringComparison fold = StringComparison.OrdinalIgnoreCase;
            if (prefixes.Any(p => p.StartsWith(prefix, fold) || prefix.StartsWith(p, fold))
                || new[] { types, Manifest, Ledger }.Any(p => p.StartsWith(prefix, fold) || p.Equals(root, fold)))
                throw new AssetFault("duplicate_path", Manifest, at);
            prefixes.Add(prefix);
        }
        return (doc, prefixes, types);
    }

    private void CheckGroups(JsonElement project)
    {
        if (!project.TryGetProperty("groups", out var groups)) return;
        AssetReader.Shape(groups, Manifest, "/groups", ["startup"], "onDemand");
        foreach (var group in groups.EnumerateObject())
        {
            var path = "/groups/" + group.Name;
            if (group.Value.ValueKind != JsonValueKind.Array || group.Name == "startup" && group.Value.GetArrayLength() == 0)
                throw new AssetFault("invalid_group", Manifest, path);
            var roots = new HashSet<string>(StringComparer.Ordinal);
            int index = 0;
            foreach (var item in group.Value.EnumerateArray())
            {
                var site = path + "/" + index++;
                if (item.ValueKind != JsonValueKind.String) throw new AssetFault("invalid_key", Manifest, site);
                roots.Add(Identities.ResolveKey(item.GetString()!, Manifest, site));
            }
            if (roots.Count != index) throw new AssetFault("duplicate_root", Manifest, path);
        }
    }

    private Dictionary<string, List<Edge>> Edges()
    {
        var edges = Assets.Keys.Order(StringComparer.Ordinal).ToDictionary(g => g, _ => new List<Edge>());
        (string Owner, AssetFault Error)? failure = null;
        foreach (var (guid, def) in definitions)
        {
            foreach (var link in def.References)
            {
                string target;
                try { target = Identities.Resolve(link.Value, link.Kind, def.File, link.Path); }
                catch (AssetFault ex) { failure ??= (guid, ex); continue; }
                edges[guid].Add(new Edge(target, def.File, link.Path));
                targets.Add((guid, link.Path), target);
                if (link.Placement != null) placed.Add((guid, link.Placement), target);
            }
        }
        if (failure is { } failed)
        {
            // Keep valid edges until all roots are known. A report should also
            // explain how the caller reached a broken nested template.
            var incoming = edges.Values.SelectMany(row => row).Select(e => e.Target).ToHashSet();
            var queue = new Queue<string>(edges.Keys.Where(k => !incoming.Contains(k)));
            var previous = new Dictionary<string, string>();
            while (queue.TryDequeue(out string? current) && current != failed.Owner)
                foreach (var link in edges[current])
                    if (previous.TryAdd(link.Target, current)) queue.Enqueue(link.Target);
            var chain = new List<string> { failed.Owner };
            while (previous.TryGetValue(chain[^1], out var parent)) chain.Add(parent);
            chain.Reverse();
            failed.Error.Data["chain"] = chain.ToArray();
            throw failed.Error;
        }
        return edges;
    }

    private static IReadOnlyList<string> Sort(Dictionary<string, List<Edge>> edges, string code)
    {
        var done = new HashSet<string>();
        var active = new Dictionary<string, int>();
        var order = new List<string>();
        var stack = new List<(string Id, int Next)>();
        foreach (var root in edges.Keys)
        {
            if (done.Contains(root)) continue;
            stack.Add((root, 0));
            active.Add(root, 0);
            while (stack.Count > 0)
            {
                var (id, index) = stack[^1];
                if (index == edges[id].Count)
                {
                    stack.RemoveAt(stack.Count - 1);
                    active.Remove(id);
                    done.Add(id);
                    order.Add(id);
                    continue;
                }
                var edge = edges[id][index];
                stack[^1] = (id, index + 1);
                if (active.TryGetValue(edge.Target, out int start))
                {
                    var error = new AssetFault(code, edge.File, edge.Path);
                    error.Data["chain"] = stack.Skip(start).Select(p => p.Id).Append(edge.Target).ToArray();
                    throw error;
                }
                if (done.Contains(edge.Target)) continue;
                active.Add(edge.Target, stack.Count);
                stack.Add((edge.Target, 0));
            }
        }
        return order.AsReadOnly();
    }

    private (IReadOnlyList<string> Chain, Component Entry, string Stable) Lookup(
        string root, IReadOnlyList<string> placements, string node, string component, string field, string source = "")
    {
        if (!definitions.TryGetValue(root, out var owner)) throw new AssetFault("missing_root", root);
        var chain = new List<string> { root };
        try
        {
            for (int i = 0; i < placements.Count; i++)
            {
                if (!placed.TryGetValue((chain[^1], placements[i]), out var child))
                    throw new AssetFault("missing_placement", owner.File,
                        source == "" || i == 0 ? source : source + "/placements/" + (i - 1));
                chain.Add(child);
            }
            var leaf = definitions[chain[^1]];
            if (!leaf.Nodes.Contains(node)) throw new AssetFault("missing_node", owner.File, source + "/node");
            if (!leaf.Components.TryGetValue(component, out var entry))
                throw new AssetFault("missing_component", owner.File, source + "/component");
            if (entry.Parent != node) throw new AssetFault("wrong_component_owner", owner.File, source + "/component");
            string stable = catalog.StableId(entry.Type, field, owner.File, source + "/field");
            return (chain.AsReadOnly(), entry, stable);
        }
        catch (AssetFault error)
        {
            error.Data["chain"] = chain.ToArray();
            throw;
        }
    }

    private void Bind(string root, Overlay row)
    {
        var (chain, entry, stable) = Lookup(root, row.Placements, row.Node, row.Component, row.Field, row.Path);
        var address = new Address(string.Join('/', row.Placements), row.Node, row.Component, stable);
        if (!overrides.TryGetValue(root, out var map)) overrides.Add(root, map = []);
        string file = definitions[root].File;
        try
        {
            if (map.ContainsKey(address)) throw new AssetFault("duplicate_override", file, row.Path);
            string path = row.Path + "/value";
            map.Add(address, (catalog.Override(entry.Type, row.Field, row.Value, file, path), path));
        }
        catch (AssetFault error)
        {
            error.Data["chain"] = chain.ToArray();
            throw;
        }
    }

    private EffectiveValue Effective(string guid, FieldValue value, string path, string layer, IReadOnlyList<string> chain)
        => new(value.TypeGuid, value.StableId, layer, definitions[guid].File, path, value.Value, value.Runtime,
            targets.GetValueOrDefault((guid, path)), chain);

    private EffectiveValue Base(IReadOnlyList<string> chain, Component entry, string stable)
    {
        var value = entry.Fields[stable];
        var path = entry.Path + (value.Supplied ? "/fields/" + SourceJson.Escape(value.SourceName) : "");
        return Effective(chain[^1], value, path, value.Supplied ? "field" : "default", chain);
    }

    public EffectiveValue Resolve(string rootGuid, IReadOnlyList<string> placements, string node,
                                  string component, string field)
    {
        placements = Array.AsReadOnly(placements.ToArray());
        var (chain, entry, stable) = Lookup(rootGuid, placements, node, component, field);
        // An outer placement wins. The placement IDs are positive decimal
        // strings, so "/" unambiguously separates each segment of the address.
        for (int i = 0; i < placements.Count; i++)
        {
            if (!overrides.TryGetValue(chain[i], out var map)) continue;
            var key = new Address(string.Join('/', placements.Skip(i)), node, component, stable);
            if (map.TryGetValue(key, out var hit))
                return Effective(chain[i], hit.Value, hit.Path, "placement", chain) with { Placements = placements };
        }
        return Base(chain, entry, stable) with { Placements = placements };
    }

    public EffectiveValue ResolveData(string rootGuid, string field)
    {
        if (!definitions.TryGetValue(rootGuid, out var def) || def.Data is not Component entry)
            throw new AssetFault("missing_data", rootGuid);
        return Base([rootGuid], entry, catalog.StableId(entry.Type, field, def.File, "/fields"));
    }

    // Count repeated placements without building the potentially exponential instance tree.
    public (BigInteger Instances, BigInteger Nodes) Count(string rootGuid)
    {
        if (!definitions.TryGetValue(rootGuid, out var root) || root.Data != null || root.Emitters.Count != 0)
            throw new AssetFault("missing_root", rootGuid);
        var counts = new Dictionary<string, (BigInteger Instances, BigInteger Nodes)>();
        foreach (var guid in Order)
        {
            if (!definitions.TryGetValue(guid, out var def)) continue;
            BigInteger instances = 1, nodes = def.Nodes.Count;
            foreach (var link in def.References)
            {
                if (link.Placement == null) continue;
                var child = counts[placed[(guid, link.Placement)]];
                instances += child.Instances;
                nodes += child.Nodes;
            }
            counts[guid] = (instances, nodes);
            if (guid == rootGuid) break;
        }
        return counts[rootGuid];
    }
}
