using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace Nova.Assets;

/// <summary>
/// The graph, its input bytes and their fingerprints live together. Keep this
/// object until the last user of an earlier view has released its resources.
/// </summary>
public sealed class PreviewSnapshot
{
    public AssetGraph Graph { get; }
    public string Digest { get; }
    public IReadOnlyDictionary<string, string> Hashes { get; }
    internal IReadOnlyDictionary<string, ReadOnlyMemory<byte>> Files { get; }

    public ReadOnlyMemory<byte> Read(string relativePath) =>
        Files.TryGetValue(relativePath, out var data) ? data :
        throw new AssetFault("missing_file", relativePath);

    internal PreviewSnapshot(IReadOnlyDictionary<string, ReadOnlyMemory<byte>> files, AssetGraph graph,
                             PreviewSnapshot? previous = null)
    {
        Files = files;
        Graph = graph;
        using var digest = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
        var hashes = new SortedDictionary<string, string>(StringComparer.Ordinal);
        foreach (string name in files.Keys.Order(StringComparer.Ordinal))
        {
            byte[] hash = previous != null && previous.Files[name].Equals(files[name])
                ? Convert.FromHexString(previous.Hashes[name])
                : SHA256.HashData(files[name].Span);
            hashes.Add(name, Convert.ToHexStringLower(hash));
            digest.AppendData(Encoding.UTF8.GetBytes(name));
            digest.AppendData([0]);
            digest.AppendData(hash);
        }
        Digest = Convert.ToHexStringLower(digest.GetHashAndReset());
        Hashes = new ReadOnlyDictionary<string, string>(hashes);
    }
}

#if NOVA_PACK_ONLY
// The package image retains only the pure byte decoder. There is no project
// root, source reader, or preview reload operation in its managed metadata.
public static class PreviewLoader
{
#else
/// <summary>
/// Development adapter. Preparing a replacement never mutates an active game.
/// The owner rechecks the input after instance preparation, before publication.
/// </summary>
public sealed class PreviewLoader(string projectRoot)
{
    private readonly SourceStore store = new(projectRoot);
    private readonly object session = new();
    private readonly List<string> decoded = [];
    private bool expanded;

    // Per prepare request. Repeated reads (including Verify) and failed
    // definition parses count. Directories, pins and PNGs are not definitions.
    public string[] Reads { get { lock (session) return store.Reads.ToArray(); } }
    public long BytesRead { get { lock (session) return store.BytesRead; } }
    public int InventoryCount { get { lock (session) return store.InventoryCount; } }
    public string[] Decoded { get { lock (session) return decoded.ToArray(); } }
    public bool Expanded { get { lock (session) return expanded; } }

    public PreviewSnapshot Prepare() => PrepareIncremental(null);

    // Re-read existing definitions and their dependency closure. Unrelated
    // assets stay at the versions pinned by the original open.
    public PreviewSnapshot Prepare(PreviewSnapshot previous, params string[] roots)
        => Refresh(previous, roots, false);

    /// <summary>
    /// Refresh the requested roots against a checked source index. A missing
    /// index, membership, pin or binding change requires a complete candidate.
    /// Verify the result before publishing. Failed requests never edit previous.
    /// </summary>
    public PreviewSnapshot PrepareIncremental(PreviewSnapshot? previous, params string[] roots)
        => Refresh(previous, roots, true);

    private AssetGraph DecodeTraced(IReadOnlyDictionary<string, ReadOnlyMemory<byte>> files) =>
        new(files, Catalog(files), decoded.Add);

    private PreviewSnapshot Refresh(PreviewSnapshot? previous, string[] roots, bool allowFull)
    {
        lock (session)
        {
            decoded.Clear();
            expanded = false;
            if (previous != null)
            {
                try
                {
                    HashSet<string>? selected = null;
                    var files = store.Capture(previous.Files, () => selected = Closure(previous.Graph, roots),
                                              allowFull, out var changed);
                    var graph = previous.Graph.UpdateValues(files, changed, decoded.Add);
                    if (graph != null) return new PreviewSnapshot(files, graph, previous);
                    if (!allowFull)
                    {
                        // The strict REF contract cannot expand its read set.
                        graph = DecodeTraced(files);
                        foreach (string path in Closure(graph, roots))
                            if (!selected!.Contains(path)) throw new AssetFault("expanded_scope", path);
                        return new PreviewSnapshot(files, graph, previous);
                    }
                }
                catch (AssetFault error) when (allowFull && error.Code is not
                        ("foreign_snapshot" or "empty_scope" or "field_out_of_range" or
                         "invalid_field_value" or "invalid_layout" or "invalid_emitter_parameter"))
                {
                    // Report structural/reference faults from the complete
                    // graph, including the same diagnostic chain as a cold open.
                }
            }
            expanded = true;
            var all = store.CaptureAll(append: previous != null);
            var complete = DecodeTraced(all);
            if (roots.Length != 0) Closure(complete, roots);
            return new PreviewSnapshot(all, complete);
        }
    }

    private static HashSet<string> Closure(AssetGraph graph, string[] roots)
    {
        var pending = new Stack<string>(roots);
        var paths = new HashSet<string>(StringComparer.Ordinal);
        while (pending.TryPop(out string? guid))
        {
            if (!graph.Identities.Paths.TryGetValue(guid, out string? path))
                throw new AssetFault("missing_root", "nova.project.json", "/groups");
            if (!paths.Add(path)) continue;
            if (graph.Dependencies.TryGetValue(guid, out var children))
                foreach (string child in children) pending.Push(child);
        }
        return paths;
    }

    public void Verify(PreviewSnapshot candidate)
    {
        lock (session) store.Verify(candidate.Files);
    }
#endif

    // All field and graph checks run over bytes, independently of physical
    // files and the development control channel.
    public static AssetGraph Decode(IReadOnlyDictionary<string, ReadOnlyMemory<byte>> files)
#if !NOVA_PACK_ONLY
        => new(files, Catalog(files));

    private static FieldCatalog Catalog(IReadOnlyDictionary<string, ReadOnlyMemory<byte>> files)
#endif
    {
        const string project = "nova.project.json";
        if (!files.TryGetValue(project, out var manifest))
            throw new AssetFault("missing_file", project);
        var doc = SourceJson.Read(project, manifest);
        if (doc.ValueKind != JsonValueKind.Object || !doc.TryGetProperty("declarations", out var decl) ||
            decl.ValueKind != JsonValueKind.Object)
            throw new AssetFault("invalid_declarations", project, "/declarations");
        if (!decl.TryGetProperty("path", out var path) || path.ValueKind != JsonValueKind.String ||
            !files.TryGetValue(path.GetString()!, out var types))
            throw new AssetFault("invalid_declarations", project, "/declarations/path");
        var catalog = new FieldCatalog(types, decl);
#if NOVA_PACK_ONLY
        return new AssetGraph(files, catalog);
#else
        return catalog;
#endif
    }
}
