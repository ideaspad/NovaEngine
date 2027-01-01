#nullable enable

using System;
using System.Runtime.InteropServices;
using System.Text;

namespace Nova.Composition;

public enum GlyphStatus : uint
{
    Ok = 0, Invalid = 1, Capacity = 2, Missing = 3, Failed = 4, Version = 5
}

public sealed class GlyphException : InvalidOperationException
{
    public GlyphStatus Status { get; }

    internal GlyphException(GlyphStatus status) : base($"NovaGlyphs returned {status}") => Status = status;
}

/// <summary>One unwrapped line. Font size and clipping dimensions are in target pixels.</summary>
public readonly record struct GlyphRequest(string Text, string Family, string Language,
                                           float FontSize, uint Weight, int Width, int Height);

/// <summary>Start and Length index the original UTF-16 text, including NewlineLength trailing units.
/// Top is relative to the mask, Baseline relative to the line top. All distances are in target pixels.</summary>
public readonly record struct GlyphLine(int Start, int Length, int NewlineLength,
                                        float Top, float Height, float Baseline);

public static class GlyphRaster
{
    private const uint Abi = 1;
    private const int MaxRequests = 65536, MaxTextBytes = 65536, MaxNameBytes = 255;
    private static readonly UTF8Encoding StrictUtf8 = new(false, true);

    [StructLayout(LayoutKind.Sequential)]
    private readonly record struct Utf8(nint Data, uint Size);

    [StructLayout(LayoutKind.Sequential)]
    private readonly record struct Request(Utf8 Text, Utf8 Family, Utf8 Language,
                                           float FontSize, uint Weight, uint Width, uint Height);

    [StructLayout(LayoutKind.Sequential)]
    internal readonly record struct Metrics(float Width, float Height, float Baseline, uint Fallbacks);

    [StructLayout(LayoutKind.Sequential)]
    internal readonly record struct Layout(float MaxWidth, uint Wrap, uint LineCount);

    [StructLayout(LayoutKind.Sequential)]
    internal readonly record struct Line(uint Length, uint NewlineLength, float Height, float Baseline);

    [DllImport("NovaGlyphs", EntryPoint = "NovaGlyphRasterize", ExactSpelling = true,
        CallingConvention = CallingConvention.Cdecl)]
    private static extern GlyphStatus Rasterize(uint abi, [In] Request[] requests, uint count,
                                                [Out] byte[] alpha, uint alphaCapacity,
                                                [Out] Metrics[] metrics, uint metricsCapacity);

    [DllImport("NovaGlyphs", EntryPoint = "NovaGlyphRasterizeLayout", ExactSpelling = true,
        CallingConvention = CallingConvention.Cdecl)]
    private static extern GlyphStatus RasterizeLayout(uint abi, [In] Request[] requests, [In] Layout[] layouts,
                                                      uint count, [Out] byte[] alpha, uint alphaCapacity,
                                                      [Out] Metrics[] metrics, uint metricsCapacity,
                                                      [Out] Line[] lines, uint lineCapacity);

    private static int Size(string value, int limit)
    {
        if (string.IsNullOrEmpty(value) || value.Contains('\0'))
            throw new GlyphException(GlyphStatus.Invalid);
        if (value.Length > limit) throw new GlyphException(GlyphStatus.Capacity);
        try
        {
            int bytes = StrictUtf8.GetByteCount(value);
            if (bytes > limit) throw new GlyphException(GlyphStatus.Capacity);
            return bytes;
        }
        catch (EncoderFallbackException)
        {
            throw new GlyphException(GlyphStatus.Invalid);
        }
    }

    /// <summary>
    /// Return independent, tightly packed A8 masks in request order, top row first.
    /// Both the encoded strings and the combined masks must each fit one managed byte array.
    /// </summary>
    public static byte[][] Render(GlyphRequest[] requests) => Render(requests, null, out _, out _);

    internal static byte[][] Render(GlyphRequest[] requests, Layout[]? layouts, out Metrics[] metrics,
                                     out Line[] lines)
    {
        ArgumentNullException.ThrowIfNull(requests);
        metrics = [];
        lines = [];
        if (layouts != null && layouts.Length != requests.Length) throw new GlyphException(GlyphStatus.Invalid);
        if (requests.Length == 0) return Array.Empty<byte[]>();
        if (requests.Length > MaxRequests) throw new GlyphException(GlyphStatus.Capacity);

        // Use the same dimensions for validation, native writes and slicing the result.
        requests = (GlyphRequest[])requests.Clone();
        long textBytes = 0, pixels = 0, lineCount = 0;
        for (int i = 0; i < requests.Length; ++i)
        {
            var r = requests[i];
            if (r.Width <= 0 || r.Height <= 0 || !float.IsFinite(r.FontSize) || r.FontSize <= 0 ||
                r.Weight is 0 or > 999)
                throw new GlyphException(GlyphStatus.Invalid);
            textBytes += Size(r.Text, MaxTextBytes) + Size(r.Family, MaxNameBytes) + Size(r.Language, MaxNameBytes);
            pixels += (long)r.Width * r.Height;
            if (layouts != null)
            {
                var spec = layouts[i];
                if (spec.LineCount == 0 || spec.LineCount > r.Text.Length + 1 ||
                    !float.IsFinite(spec.MaxWidth) || spec.MaxWidth <= 0 || spec.Wrap > 1)
                    throw new GlyphException(GlyphStatus.Invalid);
                lineCount += spec.LineCount;
            }
            if (textBytes > Array.MaxLength || pixels > Array.MaxLength || lineCount > Array.MaxLength)
                throw new GlyphException(GlyphStatus.Capacity);
        }

        var strings = new byte[(int)textBytes];
        var alpha = new byte[(int)pixels];
        var rows = new Request[requests.Length];
        metrics = new Metrics[requests.Length];
        if (layouts != null) lines = new Line[(int)lineCount];
        var pin = GCHandle.Alloc(strings, GCHandleType.Pinned);
        try
        {
            // Native strings are length-delimited views into one call-scoped UTF-8 buffer.
            nint start = pin.AddrOfPinnedObject();
            int offset = 0;
            Utf8 Encode(string value)
            {
                int size = StrictUtf8.GetBytes(value.AsSpan(), strings.AsSpan(offset));
                var view = new Utf8(start + offset, (uint)size);
                offset += size;
                return view;
            }

            for (int i = 0; i < rows.Length; ++i)
            {
                var r = requests[i];
                rows[i] = new Request(Encode(r.Text), Encode(r.Family), Encode(r.Language),
                                      r.FontSize, r.Weight, (uint)r.Width, (uint)r.Height);
            }
            var status = layouts == null
                ? Rasterize(Abi, rows, (uint)rows.Length, alpha, (uint)alpha.Length, metrics, (uint)metrics.Length)
                : RasterizeLayout(Abi, rows, layouts, (uint)rows.Length, alpha, (uint)alpha.Length,
                                  metrics, (uint)metrics.Length, lines, (uint)lines.Length);
            if (status != GlyphStatus.Ok) throw new GlyphException(status);
        }
        catch (EntryPointNotFoundException) when (layouts != null)
        {
            throw new GlyphException(GlyphStatus.Version);
        }
        finally
        {
            pin.Free();
        }

        if (requests.Length == 1) return new[] { alpha };
        var masks = new byte[requests.Length][];
        int cursor = 0;
        for (int i = 0; i < requests.Length; ++i)
        {
            int area = checked(requests[i].Width * requests[i].Height);
            masks[i] = alpha.AsSpan(cursor, area).ToArray();
            cursor += area;
        }
        return masks;
    }
}
