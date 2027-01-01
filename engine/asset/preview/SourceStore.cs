using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.RegularExpressions;
using Microsoft.Win32.SafeHandles;

namespace Nova.Assets;

public sealed class AssetFault : Exception
{
    public string Code { get; }
    public string File { get; }
    public string Path { get; }
    public long Offset { get; }

    public AssetFault(string code, string file, string path = "", long offset = 0)
        : base($"{code} at {file}{path} byte {offset}")
    {
        (Code, File, Path, Offset) = (code, file, path, offset);
    }
}

// The installed consumer retains the shared in-memory checks only. Project
// access, inventory and live snapshots belong to the development host.
#if NOVA_PACK_ONLY
public static class SourceStore
{
#else
public sealed class SourceStore
{
    private const string Manifest = "nova.project.json";
    private const string History = "assets.ids.json";
    // Same per-file, aggregate and asset budgets as nova_baker.registry.
    private const int FileLimit = 128 << 20;
    private const int SourceLimit = 1 << 30;
    private const int MetadataLimit = 32 << 20;
    private const int AssetLimit = 16384;
    private readonly string root;
    private readonly List<string> reads = new();
    private readonly List<(string[] Paths, long Count)> checks = new();
    private long bytesRead;
    private int inventoryCount;
    private readonly object session = new();
    private object latest = new();
    public IReadOnlyList<string> Reads
    {
        get
        {
            lock (session)
            {
                if (checks.Count == 0) return reads.ToArray();
                int length = checked((int)(reads.Count + checks.Sum(c => checked(c.Paths.Length * c.Count))));
                var result = new string[length];
                reads.CopyTo(result);
                int offset = reads.Count;
                foreach (var (paths, count) in checks)
                    for (long i = 0; i < count; ++i)
                    {
                        paths.CopyTo(result, offset);
                        offset += paths.Length;
                    }
                return result;
            }
        }
    }

    internal long BytesRead { get { lock (session) return bytesRead; } }
    internal int InventoryCount { get { lock (session) return inventoryCount; } }

    // Directory entries are invalidation hints only. Selected sources and the
    // three pins are always reopened, even for equal times and lengths.
    private readonly record struct Stamp(long Length, DateTime Write, DateTime Creation, long Change);

    [StructLayout(LayoutKind.Explicit, Size = 40)]
    private struct FileBasicInfo
    {
        [FieldOffset(24)] internal long ChangeTime;
    }

    [DllImport("kernel32.dll", EntryPoint = "CreateFileW", CharSet = CharSet.Unicode, ExactSpelling = true)]
    private static extern SafeFileHandle OpenMetadata(string path, uint access, uint share, IntPtr security,
                                                      uint disposition, uint flags, IntPtr template);

    [DllImport("kernel32.dll", ExactSpelling = true)]
    private static extern bool GetFileInformationByHandleEx(SafeFileHandle file, int kind,
                                                           out FileBasicInfo info, int size);

    private static long ChangeTime(string path)
    {
        if (!OperatingSystem.IsWindows()) return 0;
        // A writer can restore LastWriteTime after a same-length edit. Ask
        // only for FILE_READ_ATTRIBUTES, without following a reparse point.
        using var handle = OpenMetadata(path, 0x80, 7, IntPtr.Zero, 3, 0x00200000, IntPtr.Zero);
        return !handle.IsInvalid && GetFileInformationByHandleEx(handle, 0, out var info,
            Marshal.SizeOf<FileBasicInfo>()) ? info.ChangeTime : 0;
    }

    // A candidate retains bytes and path membership, never a chain of previous
    // snapshots. The session token prevents using a foreign index to open files.
    private sealed class Snapshot(Dictionary<string, ReadOnlyMemory<byte>> files, string catalog,
                                  object owner, object request, string[]? selection,
                                  Dictionary<string, Stamp> inventory, bool trackInventory = false)
        : ReadOnlyDictionary<string, ReadOnlyMemory<byte>>(files)
    {
        public readonly string Catalog = catalog;
        public readonly object Owner = owner;
        public readonly object Request = request;
        public readonly string[]? Selection = selection;
        public readonly Dictionary<string, Stamp> Inventory = inventory;
        public readonly bool TrackInventory = trackInventory;
    }

    public SourceStore(string root)
    {
        if (string.IsNullOrEmpty(root)) throw new AssetFault("invalid_path", root ?? "");
        this.root = Path.GetFullPath(root);
    }

    private void Begin(bool append = false)
    {
        if (!append)
        {
            reads.Clear();
            checks.Clear();
            bytesRead = 0;
            inventoryCount = 0;
        }
        latest = new object();
    }

    public IReadOnlyDictionary<string, ReadOnlyMemory<byte>> Capture() => CaptureAll(false);

    internal IReadOnlyDictionary<string, ReadOnlyMemory<byte>> CaptureAll(bool append)
    {
        lock (session)
        {
            Begin(append);
            var result = new Dictionary<string, ReadOnlyMemory<byte>>(StringComparer.Ordinal);
            var inventory = new Dictionary<string, Stamp>(StringComparer.Ordinal);
            string catalog = Scan((file, bytes) => result.Add(file, bytes), inventory);
            foreach (var (file, bytes) in result)
                if (file.EndsWith(".png", StringComparison.Ordinal))
                    ValidateImage(file, bytes, result[file + ".meta"]);
            return new Snapshot(result, catalog, session, latest, null, inventory);
        }
    }

    private Snapshot Owned(IReadOnlyDictionary<string, ReadOnlyMemory<byte>> files)
        => files is Snapshot snapshot && snapshot.Owner == session
            ? snapshot : throw new AssetFault("foreign_snapshot", Manifest);

    // Ordinary edits use the host's explicit root and dependency closure.
    // New members, moves and baseline changes require a fresh cold open.
    private static string[] Select(Snapshot baseline, IEnumerable<string> paths)
    {
        var selected = new SortedSet<string>(StringComparer.Ordinal);
        foreach (string path in paths)
        {
            if (path == null || !baseline.ContainsKey(path)) throw new AssetFault("invalid_path", path ?? "");
            if (path is Manifest or History || path == baseline.Catalog) continue;
            selected.Add(path);
            if (path.EndsWith(".png", StringComparison.Ordinal)) selected.Add(path + ".meta");
            if (path.EndsWith(".png.meta", StringComparison.Ordinal)) selected.Add(path[..^5]);
        }
        if (selected.Count == 0) throw new AssetFault("empty_scope", Manifest);
        return [Manifest, History, baseline.Catalog, .. selected];
    }

    private static bool SameBytes(ReadOnlyMemory<byte> first, ReadOnlyMemory<byte> second)
        => first.Length == second.Length && SHA256.HashData(first.Span).AsSpan().SequenceEqual(SHA256.HashData(second.Span));

    public IReadOnlyDictionary<string, ReadOnlyMemory<byte>> Capture(
        IReadOnlyDictionary<string, ReadOnlyMemory<byte>> previous, IEnumerable<string> paths)
        => Capture(previous, () => paths, false, out _);

    internal IReadOnlyDictionary<string, ReadOnlyMemory<byte>> Capture(
        IReadOnlyDictionary<string, ReadOnlyMemory<byte>> previous, Func<IEnumerable<string>> paths,
        bool trackInventory, out List<string> changed)
    {
        lock (session)
        {
            Begin();
            changed = [];
            var baseline = Owned(previous);
            var selection = Select(baseline, paths());
            CheckRoot();
            var result = new Dictionary<string, ReadOnlyMemory<byte>>(baseline, StringComparer.Ordinal);
            // Account for retained bytes before allocating new buffers. The
            // project, ledger and declarations must match the original pins.
            var selected = new HashSet<string>(selection, StringComparer.Ordinal);
            var inventory = trackInventory ? CheckInventory(baseline, selected) : baseline.Inventory;
            int sources = SourceLimit, metadata = MetadataLimit;
            foreach (var (file, bytes) in baseline)
            {
                if (selected.Contains(file)) continue;
                if (file.EndsWith(".meta", StringComparison.Ordinal)) metadata -= bytes.Length;
                else sources -= bytes.Length;
            }
            foreach (string file in selection)
            {
                bool pin = file is Manifest or History || file == baseline.Catalog;
                bool meta = pin || file.EndsWith(".meta", StringComparison.Ordinal);
                ref int budget = ref (meta ? ref metadata : ref sources);
                var bytes = Read(file, budget, meta ? "metadata_budget" : "source_budget", pin);
                budget -= bytes.Length;
                if (SameBytes(baseline[file], bytes)) continue;
                if (pin) throw new AssetFault("baseline_changed", file);
                result[file] = bytes;
                changed.Add(file);
            }
            foreach (string file in selection)
                if (file.EndsWith(".png", StringComparison.Ordinal) &&
                    (!result[file].Equals(baseline[file]) || !result[file + ".meta"].Equals(baseline[file + ".meta"])))
                    ValidateImage(file, result[file], result[file + ".meta"]);
            return new Snapshot(result, baseline.Catalog, session, latest, selection, inventory, trackInventory);
        }
    }

    // A shared definition verifies the same snapshot on every load. Compress
    // adjacent identical read sequences, including partial reads on failure.
    // Keep the capture prefix intact and expand only if a caller requests Reads.
    private void RecordCheck(int start)
    {
        var paths = CollectionsMarshal.AsSpan(reads)[start..];
        if (paths.IsEmpty) return;
        if (checks.Count != 0 && paths.SequenceEqual(checks[^1].Paths))
        {
            var last = checks[^1];
            checks[^1] = (last.Paths, last.Count + 1);
        }
        else checks.Add((paths.ToArray(), 1));
        reads.RemoveRange(start, paths.Length);
    }

    public void Verify(IReadOnlyDictionary<string, ReadOnlyMemory<byte>> snapshot) => Verify(snapshot, null);

    // Check the exact captured set. Even a late candidate with identical file
    // contents cannot supersede a more recent request on this store.
    public void Verify(IReadOnlyDictionary<string, ReadOnlyMemory<byte>> snapshot, IEnumerable<string>? paths)
    {
        lock (session)
        {
            var candidate = Owned(snapshot);
            if (candidate.Request != latest) throw new AssetFault("stale_request", Manifest);
            var selection = candidate.Selection;
            if (paths != null && (selection == null || !Select(candidate, paths).SequenceEqual(selection)))
                throw new AssetFault("read_set_mismatch", Manifest);
            int start = reads.Count;
            try
            {
                if (selection != null)
                {
                    CheckRoot();
                    if (candidate.TrackInventory) CheckInventory(candidate, new(selection, StringComparer.Ordinal));
                    foreach (string file in selection)
                        if (!SameBytes(candidate[file], Read(file, candidate[file].Length, "source_changed",
                                                            file is Manifest or History || file == candidate.Catalog)))
                            throw new AssetFault("source_changed", file);
                    return;
                }
                var remaining = new HashSet<string>(snapshot.Keys, StringComparer.Ordinal);
                Scan((file, bytes) =>
                {
                    if (!remaining.Remove(file) || !SameBytes(snapshot[file], bytes))
                        throw new AssetFault("source_changed", file);
                });
                if (remaining.Count > 0) throw new AssetFault("source_changed", remaining.First());
            }
            finally { RecordCheck(start); }
        }
    }

    private void CheckRoot()
    {
        try
        {
            for (DirectoryInfo? dir = new(root); dir != null; dir = dir.Parent)
                if ((dir.Attributes & FileAttributes.ReparsePoint) != 0)
                    throw new AssetFault("invalid_path", dir.FullName);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            throw new AssetFault("source_io", Manifest);
        }
    }

    private Dictionary<string, Stamp> CheckInventory(Snapshot baseline, HashSet<string> selected)
    {
        try
        {
            using var manifest = Parse(baseline[Manifest], Manifest);
            var reserved = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { Manifest, History, baseline.Catalog };
            var current = new Dictionary<string, Stamp>(StringComparer.Ordinal);
            Inventory(manifest.RootElement.GetProperty("assetRoots"), reserved, current);
            foreach (var (file, stamp) in current)
            {
                if (!baseline.Inventory.TryGetValue(file, out var old))
                    throw new AssetFault("source_changed", file);
                if (selected.Contains(file)) continue;
                if (stamp != old) throw new AssetFault("source_changed", file);
                // Without a reliable change time, compare the actual bytes
                // rather than trusting a cached inactive dependency.
                if (stamp.Change == 0 && !SameBytes(baseline[file],
                    Read(file, baseline[file].Length, "source_changed", false)))
                    throw new AssetFault("source_changed", file);
            }
            if (current.Count != baseline.Inventory.Count)
                throw new AssetFault("source_changed", baseline.Inventory.Keys.First(k => !current.ContainsKey(k)));
            return current;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            throw new AssetFault("source_io", Manifest);
        }
    }

    private string Scan(Action<string, ReadOnlyMemory<byte>> accept, Dictionary<string, Stamp>? inventory = null)
    {
        int sources = SourceLimit, metadata = MetadataLimit;
        ReadOnlyMemory<byte> Take(string file, bool meta, bool pin = false)
        {
            ref int budget = ref (meta ? ref metadata : ref sources);
            var bytes = Read(file, budget, meta ? "metadata_budget" : "source_budget", pin);
            budget -= bytes.Length;
            accept(file, bytes);
            return bytes;
        }

        try
        {
            CheckRoot();
            using var manifest = Parse(Take(Manifest, true, true), Manifest);
            JsonElement project = manifest.RootElement;
            if (project.ValueKind != JsonValueKind.Object ||
                !project.TryGetProperty("assetRoots", out var roots) || roots.ValueKind != JsonValueKind.Array ||
                roots.GetArrayLength() == 0 ||
                !project.TryGetProperty("identityFiles", out var ledger) || ledger.ValueKind != JsonValueKind.Array ||
                ledger.GetArrayLength() != 1 || !ledger[0].ValueEquals(History) ||
                !project.TryGetProperty("declarations", out var types) || types.ValueKind != JsonValueKind.Object ||
                !types.TryGetProperty("path", out var path) || path.ValueKind != JsonValueKind.String)
                throw new AssetFault("invalid_project", Manifest);
            string catalog = path.GetString()!;
            var reserved = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { Manifest, History };
            if (!reserved.Add(catalog)) throw new AssetFault("duplicate_path", catalog);
            if (!catalog.EndsWith(".json", StringComparison.Ordinal))
                throw new AssetFault("invalid_path", Manifest, "/declarations/path");
            var files = Inventory(roots, reserved, inventory);
            Take(History, true, true);
            Take(catalog, true, true);
            foreach (string file in files)
                Take(file, file.EndsWith(".meta", StringComparison.Ordinal));
            return catalog;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or InvalidOperationException)
        {
            throw new AssetFault("invalid_project", Manifest);
        }
    }

#endif
    private static JsonDocument Parse(ReadOnlyMemory<byte> raw, string file)
    {
        try
        {
            return JsonDocument.Parse(raw, new JsonDocumentOptions { MaxDepth = 256, AllowDuplicateProperties = false });
        }
        catch (JsonException error)
        {
            long offset = error.BytePositionInLine ?? 0;
            for (int i = 0, row = 0; i < raw.Length && row < error.LineNumber; ++i)
                if (raw.Span[i] == '\n') { offset = i + 1 + (error.BytePositionInLine ?? 0); ++row; }
            throw new AssetFault("invalid_json", file, offset: offset);
        }
    }

    // Use the same spelling rules on every host. Reject device names, ADS,
    // ambiguous case, links and junctions at every component of a chosen path.
    internal static void CheckName(string name)
    {
        foreach (string part in name.Split('/'))
        {
            string stem = part.Split('.', 2)[0].TrimEnd(' ').ToUpperInvariant();
            if (part.Length == 0 || part[^1] is '.' or ' ' ||
                part.Any(c => c < ' ' || c == 127 || "\\:<>?\"*|".Contains(c)) ||
                Regex.IsMatch(stem, @"\A(?:CON|PRN|AUX|NUL|CONIN\$|CONOUT\$|(?:COM|LPT)[1-9¹²³])\z"))
                throw new AssetFault("invalid_path", name);
        }
    }

#if !NOVA_PACK_ONLY
    private string Locate(string name, bool directory)
    {
        CheckName(name);
        var options = new EnumerationOptions
        {
            AttributesToSkip = 0, IgnoreInaccessible = false,
            MatchCasing = MatchCasing.CaseSensitive, MatchType = MatchType.Simple
        };
        string current = root;
        var parts = name.Split('/');
        for (int i = 0; i < parts.Length; ++i)
        {
            string part = parts[i];
            if (!Directory.EnumerateFileSystemEntries(current, part, options).Any(p => Path.GetFileName(p) == part))
                throw new AssetFault(directory ? "missing_root" : "missing_input", name);
            current = Path.Combine(current, part);
            var attrs = File.GetAttributes(current);
            if ((attrs & (FileAttributes.ReparsePoint | FileAttributes.Device)) != 0 ||
                attrs.HasFlag(FileAttributes.Directory) != (directory || i + 1 < parts.Length))
                throw new AssetFault("invalid_path", name);
        }
        return current;
    }

    private SortedSet<string> Inventory(JsonElement roots, HashSet<string> reserved,
                                        Dictionary<string, Stamp>? inventory)
    {
        var files = new SortedSet<string>(StringComparer.Ordinal);
        var pending = new Stack<string>();
        foreach (var item in roots.EnumerateArray())
        {
            if (item.ValueKind != JsonValueKind.String) throw new AssetFault("invalid_project", Manifest, "/assetRoots");
            string name = item.GetString()!;
            if (!reserved.Add(name)) throw new AssetFault("duplicate_path", name);
            pending.Push(name);
        }
        int count = 0;
        while (pending.TryPop(out string? name))
        {
            string directory = Locate(name, true);
            foreach (var entry in new DirectoryInfo(directory).EnumerateFileSystemInfos())
            {
                string file = name + "/" + entry.Name;
                CheckName(file);
                if (!reserved.Add(file)) throw new AssetFault("duplicate_path", file);
                var attrs = entry.Attributes;
                if (attrs.HasFlag(FileAttributes.ReparsePoint)) throw new AssetFault("invalid_path", file);
                if (attrs.HasFlag(FileAttributes.Directory)) { pending.Push(file); continue; }
                bool meta = file.EndsWith(".png.meta", StringComparison.Ordinal);
                if (!meta && !file.EndsWith(".json", StringComparison.Ordinal) && !file.EndsWith(".png", StringComparison.Ordinal))
                    throw new AssetFault("unsupported_source", file);
                if ((!meta && ++count > AssetLimit) || files.Count >= AssetLimit * 2)
                    throw new AssetFault("asset_limit", file);
                files.Add(file);
                inventoryCount++;
                if (inventory != null)
                    inventory.Add(file, new(((FileInfo)entry).Length, entry.LastWriteTimeUtc,
                                            entry.CreationTimeUtc, ChangeTime(entry.FullName)));
            }
        }
        foreach (string file in files)
            if (file.EndsWith(".meta", StringComparison.Ordinal) && !files.Contains(file[..^5]) ||
                file.EndsWith(".png", StringComparison.Ordinal) && !files.Contains(file + ".meta"))
                throw new AssetFault("unpaired_source", file);
        return files;
    }

    private ReadOnlyMemory<byte> Read(string name, int remaining, string budgetCode, bool pin)
    {
        try
        {
            using var input = File.Open(Locate(name, false), FileMode.Open, FileAccess.Read, FileShare.Read);
            reads.Add(name);
            if (pin) inventoryCount++;
            long size = input.Length;
            if (size > FileLimit) throw new AssetFault("source_too_large", name);
            if (size > remaining) throw new AssetFault(budgetCode, name);
            var result = new byte[size];
            try
            {
                input.ReadExactly(result);
                if (input.ReadByte() != -1) throw new AssetFault("source_changed", name);
            }
            finally { bytesRead += input.Position; }
            return result;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            throw new AssetFault("source_io", name);
        }
    }

#endif
    public static SourceTexture ValidateImage(string file, ReadOnlyMemory<byte> png, ReadOnlyMemory<byte> metadata)
    {
        var texture = SourceTexture.Decode(file, png.Span);
        string name = file + ".meta";
        using var declaration = Parse(metadata, name);
        var root = declaration.RootElement;
        if (root.ValueKind == JsonValueKind.Object && root.TryGetProperty("import", out var import) &&
            import.ValueKind == JsonValueKind.Object && import.TryGetProperty("slices", out var slices) &&
            slices.ValueKind == JsonValueKind.Array)
        {
            int i = 0;
            foreach (var slice in slices.EnumerateArray())
            {
                if (slice.ValueKind != JsonValueKind.Object || !slice.TryGetProperty("rect", out var rect) ||
                    !ValidRect(rect, texture.Width, texture.Height))
                    throw new AssetFault("invalid_import", name, $"/import/slices/{i}/rect");
                ++i;
            }
        }
        return texture;
    }

    internal static bool ValidRect(JsonElement rect, int width, int height)
    {
        if (rect.ValueKind != JsonValueKind.Array || rect.GetArrayLength() != 4) return false;
        Span<int> v = stackalloc int[4];
        for (int i = 0; i < 4; ++i)
            if (rect[i].ValueKind != JsonValueKind.Number || !rect[i].TryGetInt32(out v[i])) return false;
        return v[0] >= 0 && v[1] >= 0 && v[2] > 0 && v[3] > 0 && v[0] <= width - v[2] && v[1] <= height - v[3];
    }
}

// Decode the source profiles of nova_baker.atlas.texture. Limit expansion by
// the declared dimensions and consume a row at a time, including Adam7.
public sealed record SourceTexture(int Width, int Height, ReadOnlyMemory<byte> Rgba)
{
    private static readonly (int X, int Y, int Dx, int Dy)[] Passes =
    [
        (0,0,1,1), (0,0,8,8), (4,0,8,8), (0,4,4,8), (2,0,4,4), (0,2,2,4), (1,0,2,2), (0,1,1,2)
    ];

    private static uint Word(ReadOnlySpan<byte> data) => BinaryPrimitives.ReadUInt32BigEndian(data);

    public static SourceTexture Decode(string file, ReadOnlySpan<byte> png)
    {
        ReadOnlySpan<byte> signature = [137, 80, 78, 71, 13, 10, 26, 10];
        if (!png.StartsWith(signature)) throw new AssetFault("expected_png", file);
        int width = 0, height = 0, depth = 0, color = 0, channels = 0;
        bool adam = false, seen = false, closed = false, ended = false;
        ReadOnlySpan<byte> palette = default, alpha = default;
        using var compressed = new ChunkStream();
        int offset = 8;
        while (offset <= png.Length - 12)
        {
            var chunk = png[offset..];
            uint size = Word(chunk);
            if (size > chunk.Length - 12) throw new AssetFault("invalid_png_chunk", file, offset: offset);
            var kind = chunk.Slice(4, 4);
            var data = chunk.Slice(8, (int)size);
            foreach (byte c in kind)
                if (!char.IsAsciiLetter((char)c)) throw new AssetFault("invalid_png_chunk", file, offset: offset);
            if (Crc(chunk.Slice(4, data.Length + 4)) != Word(chunk[(data.Length + 8)..]))
                throw new AssetFault("invalid_png_chunk", file, offset: offset);
            offset += data.Length + 12;
            if (seen && !kind.SequenceEqual("IDAT"u8)) closed = true;
            if (kind.SequenceEqual("IHDR"u8))
            {
                if (width != 0 || size != 13) throw new AssetFault("invalid_png_header", file);
                if (Word(data) is 0 or > 4096 || Word(data[4..]) is 0 or > 4096)
                    throw new AssetFault("texture_bounds", file);
                width = (int)Word(data);
                height = (int)Word(data[4..]);
                depth = data[8];
                color = data[9];
                channels = color switch { 0 or 3 => 1, 2 => 3, 4 => 2, 6 => 4, _ => 0 };
                if (channels == 0 || depth is not (1 or 2 or 4 or 8 or 16) || depth < 8 && channels > 1 ||
                    color == 3 && depth == 16 || data[10] != 0 || data[11] != 0 || data[12] > 1)
                    throw new AssetFault("unsupported_png", file);
                adam = data[12] == 1;
            }
            else if (width == 0) throw new AssetFault("invalid_png_header", file);
            else if (kind.SequenceEqual("PLTE"u8))
            {
                if (seen || !palette.IsEmpty || !alpha.IsEmpty || color is 0 or 4 || size is 0 or > 768 ||
                    size % 3 != 0 || color == 3 && size / 3 > 1 << depth)
                    throw new AssetFault("invalid_png_palette", file);
                palette = data;
            }
            else if (kind.SequenceEqual("tRNS"u8))
            {
                if (seen || !alpha.IsEmpty || size == 0 || color is 4 or 6 ||
                    (color == 3 ? size > palette.Length / 3 : size != channels * 2))
                    throw new AssetFault("invalid_png_transparency", file);
                if (color != 3)
                    for (int i = 0; i < channels; ++i)
                        if (BinaryPrimitives.ReadUInt16BigEndian(data[(i * 2)..]) >= 1 << depth)
                            throw new AssetFault("invalid_png_transparency", file);
                alpha = data;
            }
            else if (kind.SequenceEqual("IDAT"u8))
            {
                if (closed || color == 3 && palette.IsEmpty) throw new AssetFault("invalid_png_chunk", file);
                seen = true;
                compressed.Write(data);
            }
            else if (kind.SequenceEqual("IEND"u8) && size == 0 && seen) { ended = true; break; }
            else if (kind[0] < 'a') throw new AssetFault("unsupported_png_chunk", file);
        }
        if (!ended || offset != png.Length) throw new AssetFault("invalid_png_chunk", file);
        return Inflate(file, compressed, width, height, depth, color, channels, adam, palette, alpha);
    }

    private static uint Crc(ReadOnlySpan<byte> data)
    {
        uint crc = uint.MaxValue;
        foreach (byte value in data)
        {
            crc ^= value;
            for (int i = 0; i < 8; ++i) crc = (crc >> 1) ^ ((crc & 1) == 0 ? 0 : 0xedb88320u);
        }
        return ~crc;
    }

    // ZLibStream can return EOF on a truncated trailer after producing the
    // expected rows. Only the inflater may announce a completed zlib stream.
    private sealed class ChunkStream : MemoryStream
    {
        private int Limit(int count)
        {
            if (count != 0 && Position == Length) throw new EndOfStreamException();
            // Hold back the very last byte. Otherwise read-ahead can consume
            // an appended byte and hide trailing data from our position check.
            return (int)Math.Min(count, Math.Max(1, Length - Position - 1));
        }

        public override int Read(byte[] buffer, int offset, int count) => base.Read(buffer, offset, Limit(count));
        public override int Read(Span<byte> buffer) => base.Read(buffer[..Limit(buffer.Length)]);
    }

    private static SourceTexture Inflate(string file, MemoryStream compressed, int width, int height,
        int depth, int color, int channels, bool adam, ReadOnlySpan<byte> palette, ReadOnlySpan<byte> alpha)
    {
        int bits = depth * channels;
        var pixels = new byte[4 * width * height];
        var row = new byte[(bits * width + 7) / 8];
        var previous = new byte[row.Length];
        compressed.Position = 0;
        using var z = new ZLibStream(compressed, CompressionMode.Decompress, true);
        try
        {
            foreach (var (x0, y0, dx, dy) in Passes.AsSpan(adam ? 1 : 0, adam ? 7 : 1))
            {
                if (x0 >= width || y0 >= height) continue;
                int count = (width - x0 + dx - 1) / dx;
                int stride = (bits * count + 7) / 8;
                Array.Clear(previous);
                for (int y = y0; y < height; y += dy)
                {
                    int filter = z.ReadByte();
                    if (filter is < 0 or > 4) throw new AssetFault("png_filter", file);
                    z.ReadExactly(row, 0, stride);
                    int bpp = (bits + 7) / 8;
                    for (int i = 0; filter != 0 && i < stride; ++i)
                    {
                        int a = i >= bpp ? row[i - bpp] : 0, b = previous[i], c = i >= bpp ? previous[i - bpp] : 0;
                        int value = filter switch { 1 => a, 2 => b, 3 => (a + b) / 2, _ => Paeth(a, b, c) };
                        row[i] = unchecked((byte)(row[i] + value));
                    }
                    for (int i = 0; i < count; ++i)
                        Pixel(file, row, i * bits, depth, color, channels, palette, alpha,
                              pixels.AsSpan((y * width + x0 + i * dx) * 4, 4));
                    (row, previous) = (previous, row);
                }
            }
            if (z.ReadByte() != -1 || compressed.Position != compressed.Length)
                throw new AssetFault("invalid_png_size", file);
        }
        catch (Exception e) when (e is InvalidDataException or EndOfStreamException)
        {
            throw new AssetFault("invalid_deflate", file);
        }
        return new SourceTexture(width, height, pixels);
    }

    private static int Paeth(int a, int b, int c)
    {
        int da = Math.Abs(b - c), db = Math.Abs(a - c), dc = Math.Abs(a + b - c - c);
        return da <= db && da <= dc ? a : db <= dc ? b : c;
    }

    private static void Pixel(string file, ReadOnlySpan<byte> row, int bit, int depth, int color, int channels,
                              ReadOnlySpan<byte> palette, ReadOnlySpan<byte> alpha, Span<byte> rgba)
    {
        int max = (1 << depth) - 1;
        bool transparent = !alpha.IsEmpty;
        for (int i = 0; i < channels; ++i, bit += depth)
        {
            int value = depth == 16 ? BinaryPrimitives.ReadUInt16BigEndian(row[(bit / 8)..])
                                    : (row[bit / 8] >> (8 - depth - bit % 8)) & max;
            if (color == 3)
            {
                if (value >= palette.Length / 3) throw new AssetFault("invalid_png_index", file);
                palette.Slice(value * 3, 3).CopyTo(rgba);
                rgba[3] = value < alpha.Length ? alpha[value] : (byte)255;
                return;
            }
            if (transparent && BinaryPrimitives.ReadUInt16BigEndian(alpha[(i * 2)..]) != value) transparent = false;
            rgba[i] = (byte)((value * 255 + max / 2) / max);
        }
        if (color == 4) rgba[3] = rgba[1];
        if (color is 0 or 4) rgba[1] = rgba[2] = rgba[0];
        if (color is 0 or 2) rgba[3] = transparent ? (byte)0 : (byte)255;
    }
}
