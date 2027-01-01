#if !NOVA_DEV_SESSION || NOVA_SHIPPING || NOVA_PACK_ONLY
#error Application history belongs to an explicitly enabled development host only.
#endif
#nullable enable

using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using Nova.Development;
using Nova.Gameplay;
using Recorded = Nova.Development.Observation;

namespace Nova.Application;

/// <summary>
/// Journal decisions already made by the window's input path. Neither a history
/// exchange nor its redraw callback has an entry point back to game.Update.
/// Only the window owner calls these methods, after confirming presentation.
/// </summary>
internal sealed class ApplicationHistory : IObservedProject
{
    private const long MaxSequence = (1L << 53) - 1;
    private const int MaxReply = 65536;
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    private readonly int owner = Environment.CurrentManagedThreadId;
    private readonly string session, buildId, revision, modulePin, output;
    private readonly long runtimeId, generation, mountGeneration;
    private readonly int width, height, pixelBytes;
    private readonly bool control;
    private readonly Func<(ulong Device, ulong Epoch, ulong Completion, byte[] Rgba)>? redraw;
    private readonly CommandHistory history;
    private readonly Recorded idle;
    private Recorded current;
    private string? action, withheld;
    private ulong frame, device, epoch, completion;
    private long remaining, lost;
    private bool connected, redrawing;
    internal long LatestSeq { get; private set; }
    internal JsonElement Identity { get; }
    internal bool SupportsCapture => control && redraw != null && remaining >= pixelBytes;

    internal ApplicationHistory(string session, string buildId, string revision, string modulePin,
        string output, int width, int height,
        Func<(ulong Device, ulong Epoch, ulong Completion, byte[] Rgba)>? redraw,
        long runtimeId = 0, long generation = 1, long mountGeneration = 1, bool control = false,
        long maxCaptureBytes = 512L << 20)
    {
        if (runtimeId == 0) runtimeId = Environment.ProcessId;
        if (!Guid.TryParseExact(session, "N", out var id) || id == Guid.Empty || id.ToString("N") != session ||
            !Digest(buildId) || !Digest(revision) || !Digest(modulePin) || runtimeId is < 1 or > MaxSequence ||
            generation is < 1 or > MaxSequence || mountGeneration is < 1 or > MaxSequence)
            throw new ArgumentException("Invalid development session identity.");
        if (width < 1 || height < 1 || (long)width * height > (1L << 24) || maxCaptureBytes < 0)
            throw new ArgumentException("Invalid capture bounds.");
        this.session = session;
        this.buildId = buildId;
        this.revision = revision;
        this.modulePin = modulePin;
        this.runtimeId = runtimeId;
        this.generation = generation;
        this.mountGeneration = mountGeneration;
        this.redraw = redraw;
        this.control = control;
        this.width = width;
        this.height = height;
        pixelBytes = width * height * 4;
        remaining = maxCaptureBytes;
        this.output = Directory.CreateDirectory(output).FullName;
        Identity = JsonSerializer.SerializeToElement(new
        {
            session, buildId, runtimeId, generation, contentRevision = revision, mountGeneration
        });
        // The constructor binds the fixed six-part identity. No command or
        // presentation is published until the first real decision arrives.
        current = idle = new(JsonSerializer.SerializeToElement(new { }), JsonSerializer.SerializeToElement(new
        {
            session, build = buildId, revision, id = runtimeId, runtimeGeneration = generation, mount = mountGeneration
        }));
        // Only the application can publish a decision. The optional control
        // grant concerns the external reader's redraw, never the publisher.
        history = new CommandHistory(session, this, true);
    }

    private static bool Digest(string text)
    {
        if (text is not { Length: 64 }) return false;
        foreach (char c in text) if (!char.IsAsciiHexDigitLower(c)) return false;
        return true;
    }

    private void CheckOwner()
    {
        if (owner != Environment.CurrentManagedThreadId || redrawing)
            throw new InvalidOperationException("History requires the idle window owner.");
    }

    IReadOnlyList<string> IObservedProject.Commands => action == null ? [] : [action];
    Recorded IObservedProject.Current => current;
    Recorded IObservedProject.Execute(string command, Action dispatched)
    {
        // Dispatch the immutable observation to the journal, never to the game.
        if (command != action) throw new InvalidOperationException("Mismatched decision.");
        dispatched();
        return current;
    }

    private static JsonElement Parse(string line)
    {
        if (Encoding.UTF8.GetByteCount(line) >= MaxReply) throw new InvalidDataException("Reply limit exceeded.");
        return JsonSerializer.Deserialize<JsonElement>(line);
    }

    private JsonElement Exchange(string op, long seq, List<JsonElement>? events = null)
    {
        if (!connected)
        {
            var hello = JsonSerializer.SerializeToUtf8Bytes(new { op = "hello", protocol = 2, session });
            var reply = Parse(history.Exchange(hello, static _ => { }));
            if (reply.GetProperty("result").GetString() != "ok") throw new InvalidDataException("Session expired.");
            connected = true;
        }
        var request = Identity.Deserialize<Dictionary<string, JsonElement>>()!;
        request.Add("op", JsonSerializer.SerializeToElement(op));
        request.Add("seq", JsonSerializer.SerializeToElement(seq));
        if (events != null) request.Add("command", JsonSerializer.SerializeToElement(action));
        return Parse(history.Exchange(JsonSerializer.SerializeToUtf8Bytes(request), line => events?.Add(Parse(line))));
    }

    private string? Save(byte[] pixels)
    {
        string file = FormattableString.Invariant($"{frame}.rgba");
        try
        {
            using var stream = new FileStream(Path.Combine(output, file), FileMode.CreateNew, FileAccess.Write);
            stream.Write(pixels);
            remaining -= pixelBytes;
            return file;
        }
        catch (Exception failure) when (failure is IOException or UnauthorizedAccessException)
        {
            // The decision has already happened. A full or occupied output
            // can remove the picture, but must not erase the journal entry.
            return null;
        }
    }

    internal JsonElement[] Record(ulong frame, ulong device, ulong epoch, ulong submission,
        Observation observation, uint[] words, byte[] rgba, bool dropReadback = false, bool disconnect = false)
    {
        CheckOwner();
        if (frame == 0 || frame > long.MaxValue || frame <= this.frame || device == 0 || epoch == 0 ||
            submission == 0 || (device == this.device && epoch == this.epoch && submission <= completion))
            throw new InvalidDataException("Out-of-order presentation.");
        this.frame = frame;
        this.device = device;
        this.epoch = epoch;
        completion = submission;
        withheld = null;
        // Any newer frame expires the previous capture. No state or image
        // allocation is needed on the ordinary animation path.
        current = idle;
        if (observation.Decision is not { } decision) return [];
        if (string.IsNullOrWhiteSpace(decision.Action) || decision.Action.Length > 256 ||
            words.Length is 0 or > GameFrame.MaxSprites * 10 || words.Length % 10 != 0 || rgba.Length != pixelBytes)
            throw new InvalidDataException("Invalid command observation.");
        byte[] snapshot = JsonSerializer.SerializeToUtf8Bytes(observation, Json);
        if (snapshot.Length > 48 * 1024) throw new InvalidDataException("Observation limit exceeded.");
        var tags = new uint[words.Length / 10];
        for (int i = 0; i < tags.Length; ++i) tags[i] = words[10 * i + 7];
        // Bind positions, tint, texture and object as well as the human-readable
        // tags. The paired Windows x64 adapter writes ten little-endian uint32s.
        string drawSha256 = Convert.ToHexStringLower(SHA256.HashData(MemoryMarshal.AsBytes(words.AsSpan())));
        bool attempted = !dropReadback && remaining >= pixelBytes;
        string? file = attempted ? Save(rgba) : null;
        bool missing = file == null;
        string hash = Convert.ToHexStringLower(SHA256.HashData(rgba));
        if (missing) withheld = hash;
        current = new(JsonSerializer.Deserialize<JsonElement>(snapshot), JsonSerializer.SerializeToElement(new
        {
            session, id = runtimeId, runtimeGeneration = generation, build = buildId, revision,
            mount = mountGeneration, applicationBuild = modulePin, viewport = 1, target = 1,
            targetGeneration = mountGeneration, frame, gameFrames = frame, version = 0,
            device, epoch, submission, present = completion, value = completion,
            width, height, records = tags.Length, tags, drawSha256, redrawn = false, simulatedLoss = dropReadback,
            readback = missing ? "failed" : "available", reason = missing ? "capacity" : null,
            file, storageFailure = attempted && missing, sha256 = missing ? null : hash
        }));
        action = decision.Action;
        long seq = checked(LatestSeq + 1);
        var events = new List<JsonElement>(3);
        JsonElement submitted = Exchange("submit", seq, events);
        if (submitted.GetProperty("phase").GetString() != "queued")
            throw new InvalidDataException("Rejected command journal sequence.");
        LatestSeq = seq;
        events.Add(submitted);
        JsonElement done = Exchange("execute", seq, events);
        action = null;
        if (done.GetProperty("phase").GetString() != "done")
            throw new InvalidDataException("Unconfirmed command journal delivery.");
        if (!control) events.Clear();
        if (disconnect)
        {
            // Discard only the final response. Reopening the same session can
            // retrieve the original immutable state, including its failed readback.
            history.Disconnect();
            connected = false;
            lost = seq;
            events.Add(JsonSerializer.SerializeToElement(new { @event = "disconnect" }));
        }
        else events.Add(control ? done : Query(seq));
        return events.ToArray();
    }

    internal JsonElement Query(long seq)
    {
        CheckOwner();
        ArgumentOutOfRangeException.ThrowIfNegativeOrZero(seq);
        ArgumentOutOfRangeException.ThrowIfGreaterThan(seq, MaxSequence);
        if (LatestSeq == 0) return Refuse("query", seq, "missing", "sequence");
        JsonElement row = Exchange("query", seq);
        if (lost == seq) lost = 0;
        if (control) return row;
        // The publisher is private. A read-only caller sees only a query.
        var reply = row.Deserialize<Dictionary<string, JsonElement>>()!;
        reply["role"] = JsonSerializer.SerializeToElement("read");
        return JsonSerializer.SerializeToElement(reply);
    }

    private JsonElement Refuse(string op, long seq, string result, string reason) =>
        JsonSerializer.SerializeToElement(new
        {
            protocol = 2, pipe = (string?)null, session, role = control ? "control" : "read",
            buildId, contentRevision = revision, runtimeId, generation, mountGeneration, op, seq, result, reason,
            phase = "idle", execution = "none", business = "unknown", command = (string?)null,
            state = (object?)null, receipt = (object?)null, capture = (object?)null
        });

    internal JsonElement Capture(long seq)
    {
        CheckOwner();
        ArgumentOutOfRangeException.ThrowIfNegativeOrZero(seq);
        ArgumentOutOfRangeException.ThrowIfGreaterThan(seq, MaxSequence);
        if (!control) return Refuse("capture", seq, "denied", "read_only");
        if (redraw == null) return Refuse("capture", seq, "conflict", "unavailable");
        if (LatestSeq == 0) return Refuse("capture", seq, "missing", "sequence");
        if (lost == seq) return Refuse("capture", seq, "conflict", "query_required");
        return Exchange("capture", seq);
    }

    JsonElement IObservedProject.Recapture(JsonElement original)
    {
        if (!SupportsCapture || withheld == null || original.GetProperty("frame").GetUInt64() != frame)
            throw new InvalidOperationException("No current capture available.");
        string expected = withheld;
        withheld = null;
        redrawing = true;
        try
        {
            var fresh = redraw!();
            if (fresh.Device != device || fresh.Epoch != epoch || fresh.Completion <= completion ||
                fresh.Rgba.Length != pixelBytes ||
                Convert.ToHexStringLower(SHA256.HashData(fresh.Rgba)) != expected)
                throw new InvalidDataException("Redraw changed the frozen image or target.");
            completion = fresh.Completion;
            var row = original.Deserialize<Dictionary<string, JsonElement>>()!;
            row["present"] = row["value"] = JsonSerializer.SerializeToElement(completion);
            row["redrawn"] = JsonSerializer.SerializeToElement(true);
            row["readback"] = JsonSerializer.SerializeToElement("available");
            row["reason"] = JsonSerializer.SerializeToElement((string?)null);
            row["file"] = JsonSerializer.SerializeToElement(Save(fresh.Rgba)
                ?? throw new IOException("Redraw could not be saved."));
            row["sha256"] = JsonSerializer.SerializeToElement(expected);
            return JsonSerializer.SerializeToElement(row);
        }
        finally { redrawing = false; }
    }
}
