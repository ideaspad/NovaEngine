#if !NOVA_DEV_SESSION || NOVA_SHIPPING || NOVA_PACK_ONLY
#error PresentedSource belongs to a development host only.
#endif
#nullable enable
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text.Json;

namespace Nova.DevSession;

// A row denotes one resolved field on a live object. Keep occurrences separate
// across loads even if all of their serialized addresses are identical.
internal sealed record SourceInstance(string Id, string World, string Load, string Object,
    ulong ObjectGeneration, bool Alive, object Address, object Layers, object Runtime,
    bool RuntimeOverride, bool Dynamic);
internal sealed record AlphaMask(int Width, int Height, byte[] Alpha);
internal sealed record DrawTarget(SourceInstance Instance, uint Texture, uint ObjectId);

/// <summary>
/// Capture the borrowed ten-word GameFrame rows at the presentation boundary.
/// The host owns the viewport, source resolver and receipt. A staging call,
/// failed submission or a readback alone can never publish a selection.
/// </summary>
internal sealed class PresentedSource
{
    // A decimal that round-trips to Single can represent a different value
    // when parsed as Double. Widen before JSON serialization so both pickers
    // invert the same matrix, including on texel boundaries.
    private sealed record Draw(string? Instance, ulong? ObjectGeneration, double[] Rect,
        double[] Transform, double[][] Clips, string Input, double Opacity, AlphaMask? Mask,
        uint Tag, uint Texture, uint ObjectId);
    private sealed record View(string Viewport, ulong Frame, ulong Submission, int[] Bounds,
        Draw[] Draws, bool Submitted, bool Presented);
    private sealed record Capture(View View, Dictionary<string, SourceInstance> Targets, JsonElement Instances);
    private const string Viewport = "main";
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    private readonly string session = Guid.NewGuid().ToString("N");
    private readonly int width;
    private readonly int height;
    private readonly object host;
    private Capture? shown;
    private ulong lastFrame, lastSubmission;

    internal PresentedSource(int width, int height, bool device)
    {
        if (width < 1 || height < 1) throw new ArgumentOutOfRangeException(nameof(width));
        this.width = width;
        this.height = height;
        string path = typeof(PresentedSource).Assembly.Location;
        using var file = File.OpenRead(path);
        host = new
        {
            kind = "managed", assembly = Path.GetFileName(path),
            sha256 = Convert.ToHexStringLower(SHA256.HashData(file)),
            presentation = device ? "device" : "cpu"
        };
    }

    // A successful world replacement retires all old object handles. Keep the
    // presentation clock monotone across replacements.
    internal void Retire() => shown = null;

    internal JsonElement CaptureFrame(JsonElement discovery, ulong generation, ulong mountGeneration,
        SourceInstance[] instances, bool instancesComplete, Dictionary<uint, DrawTarget> targets,
        IReadOnlySet<uint> blockers, IReadOnlyDictionary<uint, AlphaMask> masks,
        ulong frame, ulong submission, bool submitted, bool presented, ReadOnlySpan<uint> rows)
    {
        if (rows.Length % 10 != 0 || presented && !submitted ||
            submitted && (frame <= lastFrame || submission <= lastSubmission))
            throw new InvalidOperationException("Invalid or repeated receipt.");
        var draws = new Draw[rows.Length / 10];
        var selected = new Dictionary<string, SourceInstance>();
        var byId = instances.ToDictionary(row => row.Id);
        var found = new HashSet<uint>();
        for (int i = 0; i < draws.Length; ++i)
        {
            var row = rows.Slice(i * 10, 10);
            uint tag = row[7], texture = row[8], objectId = row[9];
            string input = blockers.Contains(tag) ? "block" : "pass";
            SourceInstance? source = null;
            if (targets.TryGetValue(tag, out var target))
            {
                source = target.Instance;
                if (!found.Add(tag) || texture != target.Texture || objectId != target.ObjectId ||
                    !source.Alive || !byId.TryGetValue(source.Id, out var binding) || binding != source)
                    throw new InvalidOperationException("Draw no longer matches the staged instance.");
                selected[source.Id] = source;
                input = "target";
            }
            if (texture != 0 && !masks.ContainsKey(texture))
                throw new InvalidOperationException($"Missing alpha plane for texture {texture}.");
            // GameFrame stores [a,c,tx,b,d,ty]. The observer uses [a,b,c,d,tx,ty].
            static double F(uint bits) => BitConverter.UInt32BitsToSingle(bits);
            double[] m = [F(row[0]), F(row[3]), F(row[1]), F(row[4]), F(row[2]), F(row[5])];
            var mask = masks.GetValueOrDefault(texture);
            draws[i] = new(source?.Id, source?.ObjectGeneration, [0, 0, 1, 1], m, [], input,
                (row[6] & 255) / 255.0, mask, tag, texture, objectId);
        }
        if (found.Count != targets.Count) throw new InvalidOperationException("Missing staged draw.");
        var attempt = new View(Viewport, frame, submission, [0, 0, width, height], draws, submitted, presented);
        View[] frames = presented || shown is null ? [attempt] : [shown.View, attempt];
        var fields = JsonSerializer.SerializeToElement(instances, Json);
        if (!presented && shown != null)
        {
            // Keep an older visible draw bound to its own fields. If the live
            // state moved ahead, the observation cannot authorize a source edit.
            instancesComplete &= JsonElement.DeepEquals(shown.Instances, fields);
            fields = shown.Instances;
        }
        var snapshot = JsonSerializer.SerializeToElement(new
        {
            schema = "nova.session.v1", session, runtimeId = Environment.ProcessId,
            generation, mountGeneration, host,
            sdkId = discovery.GetProperty("sdkId"), buildId = discovery.GetProperty("buildId"),
            contentRevision = discovery.GetProperty("contentRevision"),
            sourceRevision = discovery.GetProperty("sourceRevision"),
            instances = fields, instancesComplete, frames
        }, Json);
        if (submitted) (lastFrame, lastSubmission) = (frame, submission);
        if (presented) shown = new(attempt, selected, fields);
        return snapshot;
    }

    // Independent viewport pick. Feed its complete point, receipt and address
    // to the CLI, which separately checks occlusion, sharing and source layers.
    internal JsonElement Select(float x, float y)
    {
        var capture = shown ?? throw new InvalidOperationException("No confirmed presentation.");
        var view = capture.View;
        if (!(0 <= x && x < width && 0 <= y && y < height))
            throw new ArgumentOutOfRangeException(nameof(x));
        for (int i = view.Draws.Length - 1; i >= 0; --i)
        {
            var draw = view.Draws[i];
            var m = draw.Transform;
            double det = m[0] * m[3] - m[1] * m[2];
            if (det == 0) throw new InvalidOperationException("Non-invertible hit transform.");
            double dx = x - m[4], dy = y - m[5];
            double u = (dx * m[3] - dy * m[2]) / det, v = (dy * m[0] - dx * m[1]) / det;
            if (u < 0 || u >= 1 || v < 0 || v >= 1) continue;
            double coverage = draw.Opacity;
            if (draw.Mask is { } mask)
                coverage *= mask.Alpha[(int)(v * mask.Height) * mask.Width + (int)(u * mask.Width)] / 255.0;
            if (draw.Input == "pass")
            {
                if (coverage == 1) break;
                continue;
            }
            if (draw.Instance == null || coverage == 0) break;
            var target = capture.Targets[draw.Instance];
            return JsonSerializer.SerializeToElement(new
            {
                view.Viewport, view.Frame, view.Submission, point = new double[] { x, y },
                instance = target.Id, target.Address
            }, Json);
        }
        throw new InvalidOperationException("No visible field at this point.");
    }
}
