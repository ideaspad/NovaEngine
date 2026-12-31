using System.Security.Cryptography;
using System.Text.Json;

namespace Startup;

// A slot is an immutable storage location plus the digest of a signed manifest.
// Null Current means the baseline bundled with the host.
internal sealed record Slot(Guid DirectoryId, string Manifest);
internal sealed record Selection(long Generation, Slot? Current, Slot? Previous, Slot? Pending,
                                 Guid? Attempt, string[] Quarantined);
internal sealed record Launch(VerifiedPackage Package, long Generation, Guid? Attempt, string? Reason);
internal sealed record Health(Guid Attempt, long Generation, int Frame);

internal sealed class ActivationStore
{
    private readonly string root;
    private readonly Func<string, VerifiedPackage> verify;
    private readonly Action<string> checkpoint;
    private readonly string baseline;

    internal ActivationStore(string root, string baseline, Func<string, VerifiedPackage> verify,
                             Action<string> checkpoint)
    {
        this.root = Directory.CreateDirectory(root).FullName;
        this.baseline = baseline;
        this.verify = verify;
        this.checkpoint = checkpoint;
    }

    private FileStream Writer()
    {
        try
        {
            return File.Open(Path.Combine(root, "writer.lock"), FileMode.OpenOrCreate,
                             FileAccess.ReadWrite, FileShare.None);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            // Without the exclusive writer we cannot safely supersede an earlier boot.
            throw new InvalidOperationException("writer_unavailable", ex);
        }
    }

    // Both the journal and the independent writer token must authorize a transition.
    // A ready slot owns its directory ID. Only the matching attempt ID can confirm.
    // Revocation does not require creating or replacing ANY journal file.
    private static Guid ReadPermit(FileStream writer)
    {
        Span<byte> bytes = stackalloc byte[16];
        if (writer.Length != bytes.Length) return Guid.Empty;
        writer.Position = 0;
        writer.ReadExactly(bytes);
        return new Guid(bytes);
    }

    private static void SetPermit(FileStream writer, Guid permit)
    {
        writer.Position = 0;
        writer.Write(permit.ToByteArray());
        writer.SetLength(16);
        writer.Flush(flushToDisk: true);
    }

    private string Journal => Path.Combine(root, "selection.json");
    private string SlotPath(Guid directoryId) => Path.Combine(root, directoryId.ToString("N"));

    private Selection Read()
    {
        var empty = new Selection(0, null, null, null, null, []);
        if (!File.Exists(Journal)) return empty;
        try
        {
            var state = JsonSerializer.Deserialize<Selection>(File.ReadAllBytes(Journal));
            if (state is null || state.Quarantined is null || state.Generation <= 0 ||
                (state.Attempt.HasValue && state.Pending is null))
                throw new JsonException();
            return state;
        }
        catch (JsonException)
        {
            // Never select an unreferenced package by enumerating the slot directory.
            return empty;
        }
    }

    // One writer, same-volume replacement, no in-place rewrites. The probe tests
    // process interruption, not the durability of a particular device on power loss.
    private Selection Commit(Selection change, string edge)
    {
        var next = change with { Generation = checked(change.Generation + 1) };
        string temp = Path.Combine(root, edge + ".next");
        using (var stream = File.Open(temp, FileMode.Create, FileAccess.Write, FileShare.None))
        {
            JsonSerializer.Serialize(stream, next);
            stream.Flush(flushToDisk: true);
        }
        checkpoint(edge + ".before");
        File.Move(temp, Journal, overwrite: true);
        checkpoint(edge + ".after");
        return next;
    }

    private (VerifiedPackage package, string identity) Open(Guid id)
    {
        string directory = SlotPath(id);
        using var manifest = File.OpenRead(Path.Combine(directory, "manifest.json"));
        var verified = verify(directory);
        return (verified, Convert.ToHexStringLower(SHA256.HashData(manifest)));
    }

    internal Slot Stage(string source)
    {
        using var writer = Writer();
        var state = Read();
        if (state.Pending is not null) throw new InvalidOperationException("busy");
        var id = Guid.NewGuid();
        string destination = Directory.CreateDirectory(SlotPath(id)).FullName;
        foreach (var name in new[] { "manifest.json", "manifest.sig", "Rule.dll", "Eligibility.dll" })
        {
            string from = Path.Combine(source, name);
            if (name == "Eligibility.dll" && !File.Exists(from)) continue;
            using var input = File.OpenRead(from);
            if (input.Length > 4 << 20) throw new InvalidDataException("package_size");
            using var output = File.Create(Path.Combine(destination, name));
            input.CopyTo(output);
            output.Flush(flushToDisk: true);
        }
        var (_, digest) = Open(id);
        if (state.Quarantined.Contains(digest)) throw new InvalidDataException("quarantined");
        if (state.Current?.Manifest == digest) throw new InvalidDataException("already_confirmed");
        var slot = new Slot(id, digest);
        SetPermit(writer, id);
        Commit(state with { Pending = slot }, "ready");
        return slot;
    }

    private VerifiedPackage? TryOpen(Slot slot)
    {
        try
        {
            var (module, identity) = Open(slot.DirectoryId);
            return identity == slot.Manifest ? module : null;
        }
        catch (Exception ex) when (ex is IOException or InvalidDataException or UnauthorizedAccessException
                                   or CryptographicException or JsonException or BadImageFormatException)
        {
            return null;
        }
    }

    private Selection Reject(FileStream writer, Selection state, Slot slot)
    {
        var rejected = state with
        {
            Pending = null,
            Attempt = null,
            Quarantined = [.. state.Quarantined, slot.Manifest]
        };
        bool revoked = true;
        if (state.Pending is not null)
        {
            try { SetPermit(writer, Guid.Empty); }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
            {
                revoked = false;
            }
        }
        try { return Commit(rejected, "reject"); }
        catch (Exception ex) when (revoked && ex is IOException or UnauthorizedAccessException)
        {
            // The token already prevents stale confirmation or automatic retry.
            // If neither durable revocation path works, fail before entering gameplay.
            return rejected;
        }
    }

    internal Launch Select()
    {
        using var writer = Writer();
        var state = Read();
        string? reason = null;

        if (state.Pending is { } pending)
        {
            // A newer start supersedes any older, unconfirmed attempt. Even a
            // process killed while writing the intent must not auto-retry it.
            if (state.Attempt.HasValue || ReadPermit(writer) != pending.DirectoryId)
                reason = "unconfirmed";
            else if (TryOpen(pending) is not { } package)
                reason = "candidate_changed";
            else
            {
                try
                {
                    var attempt = Guid.NewGuid();
                    SetPermit(writer, attempt);
                    var written = Commit(state with { Attempt = attempt }, "attempt");
                    return new Launch(package, written.Generation, written.Attempt, null);
                }
                catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
                {
                    reason = "attempt_write";
                }
            }
            state = Reject(writer, state, pending);
        }

        while (state.Current is { } current)
        {
            if (TryOpen(current) is { } active) return new Launch(active, state.Generation, null, reason);
            state = Reject(writer, state with { Current = state.Previous, Previous = null }, current);
            reason = "confirmed_changed";
        }
        return new Launch(verify(baseline), state.Generation, null, reason);
    }

    internal void Confirm(Health health)
    {
        using var writer = Writer();
        var state = Read();
        if (ReadPermit(writer) != health.Attempt || state.Attempt != health.Attempt ||
            state.Generation != health.Generation ||
            state.Pending is null || health.Frame != 1)
            throw new InvalidOperationException("stale_health");
        if (TryOpen(state.Pending) is null) throw new InvalidDataException("candidate_changed");
        Commit(state with
        {
            Previous = state.Current,
            Current = state.Pending,
            Pending = null,
            Attempt = null
        }, "confirmed");
    }
}
