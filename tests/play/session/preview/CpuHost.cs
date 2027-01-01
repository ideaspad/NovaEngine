#nullable enable
using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.Runtime.CompilerServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using Nova.Gameplay;
using Nova.Language;

namespace Live;

// Off-screen test only. Rasterize the same command rows to a CPU front buffer
// and identify that mode in every capture. Never open a window or claim a GPU receipt.
internal sealed class CpuHost
{
#if STARFALL
    private const int Width = 960, Height = 540;
    private const string Key = "starfall:hangar";
#else
    private const int Width = 432, Height = 720;
    private const string Key = "starport:port";
#endif
    private readonly Dictionary<uint, byte[]> textures = [];
    private byte[] shown = [];
    private ulong sequence;

    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame NewFrame(Session session, ulong now, ulong elapsed,
                                            ReadOnlySpan<uint> input, Span<uint> commands);

    private void Paint(ReadOnlySpan<uint> rows)
    {
        byte[] next = new byte[Width * Height * 4];
        for (int n = 0; n < rows.Length; n += 10)
        {
            var row = rows.Slice(n, 10);
            static float F(uint bits) => BitConverter.UInt32BitsToSingle(bits);
            double a = F(row[0]), c = F(row[1]), x = F(row[2]), b = F(row[3]), d = F(row[4]), y = F(row[5]);
            double det = a * d - b * c;
            if (det == 0) throw new InvalidDataException("Zero area.");
            var image = textures[row[8]];
            int w = BinaryPrimitives.ReadUInt16LittleEndian(image.AsSpan(4));
            int h = BinaryPrimitives.ReadUInt16LittleEndian(image.AsSpan(6));
            int x0 = Math.Max(0, (int)Math.Floor(x + Math.Min(a, 0) + Math.Min(c, 0)));
            int x1 = Math.Min(Width, (int)Math.Ceiling(x + Math.Max(a, 0) + Math.Max(c, 0)));
            int y0 = Math.Max(0, (int)Math.Floor(y + Math.Min(b, 0) + Math.Min(d, 0)));
            int y1 = Math.Min(Height, (int)Math.Ceiling(y + Math.Max(b, 0) + Math.Max(d, 0)));
            for (int j = y0; j < y1; ++j)
            for (int i = x0; i < x1; ++i)
            {
                double dx = i + .5 - x, dy = j + .5 - y;
                double u = (d * dx - c * dy) / det, v = (a * dy - b * dx) / det;
                if (u < 0 || u >= 1 || v < 0 || v >= 1) continue;
                int source = 8 + 4 * ((int)(v * h) * w + (int)(u * w)), dest = 4 * (j * Width + i);
                int alpha = image[source + 3] * (byte)row[6] / 255;
                for (int channel = 0; channel < 4; ++channel)
                {
                    int tint = (byte)(row[6] >> (24 - channel * 8));
                    int value = channel == 3 ? 255 : image[source + channel] * tint / 255;
                    next[dest + channel] = (byte)((alpha * value + (255 - alpha) * next[dest + channel] + 127) / 255);
                }
            }
        }
        shown = next;
    }

    private object Draw(SourcePreview preview, JsonElement request)
    {
        if (request.TryGetProperty("discovery", out var discovery))
            preview.Reload(discovery, request.GetProperty("copies").GetInt32());
        Span<uint> commands = stackalloc uint[3 + 10 * GameFrame.MaxSprites];
        commands.Clear();
        commands[0] = 0x4e470002;
        uint[] input = [commands[0], Width, Height, 0, 0, 0, 0, 0, 0];
        var elapsed = request.GetProperty("elapsed").GetUInt64();
        var frame = NewFrame(default, ++sequence * 500_000_000, elapsed, input, commands);
        var view = preview.Step(ref frame);
        var rows = commands.Slice(3, 10 * frame.SpriteCount);
        bool present = request.GetProperty("present").GetBoolean();
        if (present) Paint(rows);
        var observation = preview.Present(sequence, sequence, true, present, rows);
        var point = request.GetProperty("point");
        JsonElement? selection;
        try { selection = preview.Select(point[0].GetSingle(), point[1].GetSingle()); }
        catch (InvalidOperationException ex) when (!present && ex.Message == "No confirmed presentation.")
        { selection = null; }
        JsonElement? Probe(JsonElement at)
        {
            try { return preview.Select(at[0].GetSingle(), at[1].GetSingle()); }
            catch (InvalidOperationException ex) when (ex.Message == "No visible field at this point.") { return null; }
        }
        var probes = new List<JsonElement?>();
        if (request.TryGetProperty("probes", out var coordinates))
            foreach (var at in coordinates.EnumerateArray()) probes.Add(Probe(at));
        return new
        {
            observation, selection, view, probes,
            probe = request.TryGetProperty("probe", out var extra) ? Probe(extra) : null,
            cpuSha256 = Convert.ToHexStringLower(SHA256.HashData(shown))
        };
    }

    public static int Main(string[] args)
    {
        Console.InputEncoding = Console.OutputEncoding = new UTF8Encoding(false);
        var host = new CpuHost();
        host.textures.Add(0, [78, 82, 71, 49, 1, 0, 1, 0, 255, 255, 255, 255]);
        foreach (string path in Directory.EnumerateFiles(args[1], "*.rgba"))
            host.textures.Add(uint.Parse(Path.GetFileNameWithoutExtension(path)), File.ReadAllBytes(path));
        using var world = new World();
        using var preview = new SourcePreview(world, args[0], Key, Width, Height, device: false);
        while (Console.ReadLine() is string line)
        {
            using var request = JsonDocument.Parse(line);
            var response = host.Draw(preview, request.RootElement);
            Console.WriteLine(JsonSerializer.Serialize(response, JsonSerializerOptions.Web));
        }
        return 0;
    }
}
