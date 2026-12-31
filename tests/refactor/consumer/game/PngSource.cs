#if !NOVA_PACK_ONLY
using System;
using System.Globalization;
using System.Security.Cryptography;
using System.Text.Json;
using Nova.Assets;

// An image and its slice belong to one candidate. A save between capture
// and staging cannot change either through a second file-system lookup.
internal sealed class PngSource
{
    private readonly byte[] png;
    private readonly ReadOnlyMemory<byte> rgba;

    internal ulong Guid { get; }
    internal ulong LocalId { get; }
    internal string Path { get; }
    internal string Digest { get; }
    internal string MetaDigest { get; }
    internal uint Width { get; }
    internal uint Height { get; }
    internal uint X { get; }
    internal uint Y { get; }
    internal uint SliceWidth { get; }
    internal uint SliceHeight { get; }
    internal ReadOnlySpan<byte> Bytes => png;
    internal ReadOnlySpan<byte> Rgba => rgba.Span;

    private PngSource(PreviewSnapshot snapshot, ulong guid, ulong localId, string meta, JsonElement rect)
    {
        Guid = guid;
        LocalId = localId;
        Path = meta[..^".meta".Length];
        png = snapshot.Read(Path).ToArray();
        Digest = VerifiedHash(snapshot, Path, png);
        MetaDigest = VerifiedHash(snapshot, meta, snapshot.Read(meta).Span);
        var image = SourceTexture.Decode(Path, png);
        Width = checked((uint)image.Width);
        Height = checked((uint)image.Height);
        rgba = image.Rgba;
        X = checked((uint)rect[0].GetInt32());
        Y = checked((uint)rect[1].GetInt32());
        SliceWidth = checked((uint)rect[2].GetInt32());
        SliceHeight = checked((uint)rect[3].GetInt32());
        if (X >= Width || Y >= Height || SliceWidth == 0 || SliceHeight == 0 ||
            SliceWidth > Width - X || SliceHeight > Height - Y)
            throw new AssetFault("invalid_import", meta, "/import/slices");
    }

    private static string VerifiedHash(PreviewSnapshot snapshot, string path, ReadOnlySpan<byte> bytes)
    {
        string digest = Convert.ToHexStringLower(SHA256.HashData(bytes));
        if (!snapshot.Hashes.TryGetValue(path, out var expected) || digest != expected)
            throw new AssetFault("snapshot_mismatch", path);
        return digest;
    }

    internal static PngSource Capture(PreviewSnapshot snapshot, ulong guid, ulong localId)
    {
        var graph = snapshot.Graph;
        string id = guid.ToString("x16", CultureInfo.InvariantCulture);
        if (!graph.Identities.Paths.TryGetValue(id, out string? meta))
            throw new AssetFault("missing_reference", "assets.ids.json", "/" + id);
        if (!meta.EndsWith(".png.meta", StringComparison.Ordinal))
            throw new AssetFault("wrong_type", meta, "/type");
        var texture = graph.Assets[id];
        string key = localId.ToString(CultureInfo.InvariantCulture);
        if (texture.TryGetProperty("import", out var import) && import.TryGetProperty("slices", out var slices))
            foreach (var slice in slices.EnumerateArray())
                if (slice.GetProperty("localId").GetString() == key)
                    return new PngSource(snapshot, guid, localId, meta, slice.GetProperty("rect"));
        throw new AssetFault("missing_slice", meta, "/import/slices");
    }
}
#endif
