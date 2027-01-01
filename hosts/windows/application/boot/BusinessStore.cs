#nullable enable
using System;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text.Json;
using static Nova.Application.BusinessFormat;

namespace Nova.Application;

// The store contains only immutable three-file packages plus a single-writer activation journal.
// The installation is read-only. No decision is made by enumerating directories or by version text.
internal sealed class BusinessStore
{
    private sealed record Slot(Guid Id, string Manifest);
    private sealed record State(long Generation, Slot? Current, Slot? Previous, Slot? Ready, Guid? Attempt,
                                string[] Quarantined);
    internal sealed record Launch(BusinessImage Image, long Generation, Guid? Attempt, string? Reason);

    private readonly string root;
    private readonly BusinessImage installed;
    private string Journal => Path.Combine(root, "selection.json");
    private string SlotPath(Guid id) => Path.Combine(root, id.ToString("N"));

    internal BusinessStore(string saveRoot, BusinessImage installed)
    {
        this.installed = installed;
        var directory = Directory.CreateDirectory(Path.Combine(saveRoot, "business"));
        Plain(directory.FullName);
        root = Directory.CreateDirectory(Path.Combine(directory.FullName, installed.Manifest.BaselineSha256)).FullName;
        Plain(root);
    }

    private FileStream Writer() => BusinessFormat.Writer(Path.Combine(root, "writer.lock"));

    private static Guid Permit(FileStream writer)
    {
        if (writer.Length != 16) return Guid.Empty;
        Span<byte> bytes = stackalloc byte[16];
        writer.Position = 0;
        writer.ReadExactly(bytes);
        return new Guid(bytes);
    }

    private static void Permit(FileStream writer, Guid id)
    {
        writer.Position = 0;
        writer.Write(id.ToByteArray());
        writer.SetLength(16);
        writer.Flush(flushToDisk: true);
    }

    private State ReadState()
    {
        if (!File.Exists(Journal))
        {
            Require(!Directory.Exists(Journal), "journal_directory");
            return new State(0, null, null, null, null, []);
        }
        static bool Valid(Slot? slot) => slot == null || (slot.Id != Guid.Empty && Digest(slot.Manifest));
        var data = Read(Journal, 1 << 20);
        var state = JsonSerializer.Deserialize<State>(data);
        Require(state != null && state.Generation > 0 && state.Generation < long.MaxValue &&
                Valid(state.Current) && Valid(state.Previous) && Valid(state.Ready) &&
                (state.Attempt == null || (state.Attempt != Guid.Empty && state.Ready != null)) &&
                state.Quarantined != null && state.Quarantined.Length <= 4096 && state.Quarantined.All(Digest) &&
                JsonSerializer.SerializeToUtf8Bytes(state).AsSpan().SequenceEqual(data), "journal_format");
        return state;
    }

    private State Commit(State change, string step)
    {
        var next = change with { Generation = checked(change.Generation + 1) };
        Require(next.Quarantined.Length <= 4096, "quarantine_full");
        var bytes = JsonSerializer.SerializeToUtf8Bytes(next);
        string temp = Path.Combine(root, step + "-" + Guid.NewGuid().ToString("N") + ".next");
        Write(temp, bytes);
        File.Move(temp, Journal, overwrite: true);
        return next;
    }

    internal string Stage(string source)
    {
        using var writer = Writer();
        var state = ReadState();
        Require(state.Ready == null, "update_busy");
        var package = Load(source, installed.Manifest.Baseline.Trust, installed.Manifest.BaselineSha256);
        Require(package.Manifest.Version != "A" && package.Digest != state.Current?.Manifest &&
                !state.Quarantined.Contains(package.Digest), "update_ineligible");
        var ready = new Slot(Guid.NewGuid(), package.Digest);
        Publish(SlotPath(ready.Id), package);
        Require(TryOpen(ready) != null, "staged_bytes");
        Permit(writer, ready.Id);
        Commit(state with { Ready = ready }, "ready");
        return ready.Manifest;
    }

    private BusinessImage? TryOpen(Slot slot)
    {
        try
        {
            var image = Load(SlotPath(slot.Id), installed.Manifest.Baseline.Trust, installed.Manifest.BaselineSha256);
            return image.Digest == slot.Manifest && image.Manifest.Version != "A" ? image : null;
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or JsonException or
                                      InvalidDataException or CryptographicException or BadImageFormatException)
        {
            return null;
        }
    }

    private State Reject(FileStream writer, State state, Slot slot)
    {
        var denied = state with
        {
            Ready = null, Attempt = null, Quarantined = [.. state.Quarantined, slot.Manifest]
        };
        // If a write fails, revocation must still prevent stale confirmation and automatic retry.
        bool revoked = false;
        if (state.Ready != null)
        {
            try
            {
                Permit(writer, Guid.Empty);
                revoked = true;
            }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException) { }
        }
        try { return Commit(denied, "quarantine"); }
        catch (Exception error) when (revoked && error is IOException or UnauthorizedAccessException)
        {
            return denied;
        }
    }

    internal Launch Select()
    {
        using var writer = Writer();
        var state = ReadState();
        string? reason = null;
        if (state.Ready is { } ready)
        {
            if (state.Attempt != null || Permit(writer) != ready.Id) reason = "unconfirmed";
            else if (TryOpen(ready) is not { } next) reason = "candidate_changed";
            else
            {
                try
                {
                    var attempt = Guid.NewGuid();
                    Permit(writer, attempt);
                    var committed = Commit(state with { Attempt = attempt }, "attempt");
                    return new Launch(next, committed.Generation, attempt, null);
                }
                catch (Exception error) when (error is IOException or UnauthorizedAccessException)
                {
                    // If the selection might already have committed, stop. Only a proven old
                    // generation under the same writer permits fallback in this process.
                    var actual = ReadState();
                    Require(actual.Generation == state.Generation && actual.Ready == ready && actual.Attempt == null &&
                            state.Current == actual.Current && state.Previous == actual.Previous, "attempt_unknown");
                    reason = "attempt_write";
                }
            }
            state = Reject(writer, state, ready);
        }
        while (state.Current is { } current)
        {
            if (TryOpen(current) is { } confirmed) return new Launch(confirmed, state.Generation, null, reason);
            state = Reject(writer, state with { Current = state.Previous, Previous = null }, current);
            reason = "confirmed_changed";
        }
        return new Launch(installed, state.Generation, null, reason);
    }

    internal void Confirm(Launch launch)
    {
        if (launch.Attempt is not { } attempt) return;
        using var writer = Writer();
        var state = ReadState();
        Require(state.Ready != null && state.Attempt == attempt && Permit(writer) == attempt &&
                state.Generation == launch.Generation && state.Ready.Manifest == launch.Image.Digest, "stale_health");
        Require(TryOpen(state.Ready) != null, "candidate_changed");
        Commit(state with { Previous = state.Current, Current = state.Ready, Ready = null, Attempt = null }, "confirm");
    }
}
