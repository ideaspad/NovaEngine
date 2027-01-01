#if !NOVA_PACK_ONLY
#nullable enable
using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.Security.Cryptography;
using Nova.Gameplay;

namespace Nova.Application;

// The project supplies the texture table. Upload synchronously and retain
// only the digests of the exact bytes accepted by the renderer.
internal sealed class SourceImages
{
    private const int Count = GameFrame.MaxTextures;
    private const int FileLimit = 16 << 20, BatchLimit = 64 << 20;
    private readonly string root;
    private readonly string[] paths = new string[Count];
    private string[] pins = [];

    internal string[] Pins => (string[])pins.Clone();

    internal SourceImages(string path, string[] slots)
    {
        root = Path.GetFullPath(path);
        if (slots.Length != Count) throw new InvalidDataException($"Expected {Count} PNG slots.");
        var names = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        for (int i = 0; i < Count; ++i)
        {
            string name = slots[i];
            if (string.IsNullOrEmpty(name) || !name.EndsWith(".png", StringComparison.Ordinal) ||
                name.Length <= 4 || !names.Add(name))
                throw new InvalidDataException($"Invalid PNG slot {i}.");
            string stem = name[..^4];
            if (stem is "con" or "prn" or "aux" or "nul" ||
                (stem.Length == 4 && stem[..3] is "com" or "lpt" && char.IsAsciiDigit(stem[3])))
                throw new InvalidDataException($"Reserved PNG name at slot {i}.");
            foreach (char c in stem)
                if (!char.IsAsciiLetterLower(c) && !char.IsAsciiDigit(c) && c is not ('_' or '-'))
                    throw new InvalidDataException($"Invalid PNG name at slot {i}.");
            paths[i] = Path.Combine(root, name);
        }
    }

    private static void Validate(string path)
    {
        if ((File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0)
            throw new InvalidDataException("Expected local PNG inputs without links.");
    }

    private InvalidDataException Rejection(uint status, string[] next)
    {
        // A failed batch has no per-file receipt. Never accuse one particular
        // image when more than one candidate changed.
        string cause = status switch
        {
            2704 => "input or decode failure",
            2706 => "capacity exceeded",
            _ => "texture staging failed"
        };
        var candidates = new List<string>();
        for (int i = 0; i < Count; ++i)
            if (pins.Length <= i || pins[i] != next[i])
                candidates.Add($"slot {i} ({Path.GetFileName(paths[i])})");
        return new InvalidDataException($"PNG batch rejected ({status}), {cause}. Candidates [{string.Join(", ", candidates)}].");
    }

    internal int Reload(Func<byte[], uint, uint> upload)
    {
        // Hold all read handles until the native call returns. A partial
        // write or failed open leaves every previous slot and digest intact.
        var sources = new FileStream[Count];
        try
        {
            Validate(root);
            int bytes = Count * sizeof(uint);
            for (int i = 0; i < Count; ++i)
            {
                Validate(paths[i]);
                sources[i] = new FileStream(paths[i], FileMode.Open, FileAccess.Read, FileShare.Read);
                long length = sources[i].Length;
                if (length is <= 0 or > FileLimit || bytes + length > BatchLimit)
                    throw new InvalidDataException($"Empty or excessive PNG batch at slot {i} ({Path.GetFileName(paths[i])}).");
                bytes += (int)length;
            }

            byte[] batch = new byte[bytes];
            var next = new string[Count];
            int offset = 0, changes = 0;
            for (int i = 0; i < Count; ++i)
            {
                int length = checked((int)sources[i].Length);
                Span<byte> size = batch.AsSpan(offset, sizeof(uint));
                offset += sizeof(uint);
                Span<byte> png = batch.AsSpan(offset, length);
                sources[i].ReadExactly(png);
                next[i] = Convert.ToHexStringLower(SHA256.HashData(png));
                if (pins.Length > i && pins[i] == next[i])
                {
                    // The previous comparison may have used this slice.
                    size.Clear();
                    continue;
                }
                BinaryPrimitives.WriteUInt32LittleEndian(size, (uint)length);
                offset += length;
                ++changes;
            }

            if (changes == 0) return 0;
            uint status = upload(batch, (uint)offset);
            if (status is >= 2700 and < 2800) throw Rejection(status, next);
            if (status != 0) throw new InvalidOperationException($"PNG upload failed ({status}).");
            pins = next;
            return changes;
        }
        finally
        {
            foreach (var source in sources) source?.Dispose();
        }
    }
}
#endif
