#nullable enable
using System;
using System.Collections.Generic;
using System.IO;
using System.Security.Cryptography;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;

namespace Project;

// One local player and activity. Negative balance means no authoritative answer.
internal readonly record struct BadgeResult(string Status, string RequestId, int Balance, int Requests, bool Credited);

internal sealed class BadgeAccount
{
    private const int Minimum = 6;
    private const int MaxBytes = 1 << 20;
    private readonly string root;
    private bool opened;
    private volatile Book? snapshot;
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);

    private sealed record Ticket(string RequestId, bool Won, int Crystals, int Minimum, string State)
    {
        internal static readonly Ticket Empty = new("", false, 0, 0, "unclaimed");
        internal string Outcome => Won && Crystals >= Minimum ? "claimed" : "rejected";
        internal bool Valid => Guid.TryParseExact(RequestId, "N", out _) && Won && Crystals is >= 6 and <= 8
            && Minimum > 0 && (State == "pending" || State == Outcome);
    }

    private sealed record Document<T>(int Version, string Kind, string App, string Player, string Activity,
                                       T Data, string Checksum);

    private sealed record Book(int Balance, Ticket[] Requests)
    {
        internal Ticket Last => Requests.Length == 0 ? Ticket.Empty : Requests[^1];

        internal void Check(Ticket credential, Ticket progress)
        {
            if (Requests == null) throw new InvalidDataException("Missing badge ledger.");
            var ids = new HashSet<string>(StringComparer.Ordinal);
            for (int i = 0; i < Requests.Length; i++)
            {
                var t = Requests[i];
                if (t == null || !t.Valid || !ids.Add(t.RequestId)
                    || (i != Requests.Length - 1 && t.State != "rejected"))
                    throw new InvalidDataException("Invalid badge request history.");
            }
            if (Balance != (Last.State == "claimed" ? 1 : 0))
                throw new InvalidDataException("Invalid badge balance.");
            Verify(credential);
            Verify(progress);
        }

        private void Verify(Ticket saved)
        {
            if (saved == Ticket.Empty) return;
            var known = Array.Find(Requests, t => t.RequestId == saved.RequestId);
            // A pending client request can precede delivery. A settled one must
            // already exist in the ledger, even after a client save rollback.
            if (saved.State == "pending" && (known == null || known with { State = "pending" } == saved)) return;
            if (known != saved) throw new InvalidDataException("Badge ledger contradicts a saved receipt.");
        }
    }

    internal BadgeAccount(string saveRoot)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(saveRoot);
        root = Path.Combine(Path.GetFullPath(saveRoot), "badge");
    }

    private static string Location(string directory, string kind) =>
        Path.Combine(directory, kind == "ledger" ? "ledger" : "client", kind + ".json");

    private static byte[] Encode<T>(string kind, T value)
    {
        var doc = new Document<T>(1, kind, "starfall", "local", "flight", value, "");
        var bytes = JsonSerializer.SerializeToUtf8Bytes(doc, Json);
        var checksum = Convert.ToHexStringLower(SHA256.HashData(bytes));
        return JsonSerializer.SerializeToUtf8Bytes(doc with { Checksum = checksum }, Json);
    }

    private T Read<T>(string kind) where T : class
    {
        using var file = File.OpenRead(Location(root, kind));
        if (file.Length is <= 0 or > MaxBytes) throw new InvalidDataException("Invalid badge record size.");
        byte[] bytes = new byte[(int)file.Length];
        file.ReadExactly(bytes);
        var data = JsonSerializer.Deserialize<Document<T>>(bytes, Json)?.Data;
        if (data == null || !bytes.AsSpan().SequenceEqual(Encode(kind, data)))
            throw new InvalidDataException($"Invalid badge {kind}.");
        return data;
    }

    // Only private, immutable images are flushed in parallel. Readers never
    // open these names. Publication stays ordered under the writer lock.
    internal sealed class Replacement(string target, byte[] bytes, Action? after)
    {
        private string temp = target + "." + Guid.NewGuid().ToString("N") + ".tmp";
        private string Target => target;
        private bool staged;

        internal void Prepare()
        {
            if (bytes.Length > MaxBytes) throw new InvalidDataException("Badge history full.");
            using var stream = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None);
            staged = true;
            stream.Write(bytes);
            stream.Flush(flushToDisk: true);
        }

        internal bool Matches(Replacement candidate)
        {
            if (!candidate.staged || candidate.Target != target) return false;
            using var file = File.OpenRead(candidate.temp);
            if (file.Length != bytes.Length || bytes.Length > MaxBytes) return false;
            byte[] actual = new byte[bytes.Length];
            file.ReadExactly(actual);
            return actual.AsSpan().SequenceEqual(bytes);
        }

        internal void Adopt(Replacement candidate)
        {
            // Take only the verified file, never the old snapshot or callback.
            temp = candidate.temp;
            candidate.staged = false;
            staged = true;
        }

        internal void Publish()
        {
            File.Move(temp, target, overwrite: true);
            staged = false;
            after?.Invoke();
        }

        internal void Discard()
        {
            if (!staged) return;
            try { File.Delete(temp); staged = false; }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
    }

    private static Replacement Stage<T>(string directory, string kind, T data, Action? after = null) =>
        new(Location(directory, kind), Encode(kind, data), after);

    private static void Prepare(Replacement[] writes)
    {
        if (writes.Length == 1) writes[0].Prepare();
        else Task.WhenAll(Array.ConvertAll(writes, file => Task.Run(file.Prepare))).GetAwaiter().GetResult();
    }

    internal sealed class PreparedClaim(BadgeAccount owner, int gems, string id, Replacement[] writes) : IDisposable
    {
        private Replacement[]? files = writes;
        internal string Id => id;

        internal Replacement[]? Take(BadgeAccount account, int count) =>
            account == owner && count == gems ? Interlocked.Exchange(ref files, null) : null;

        public void Dispose()
        {
            if (Interlocked.Exchange(ref files, null) is { } remaining)
                foreach (var file in remaining) file.Discard();
        }
    }

    private static bool Reuse(Replacement[] writes, Replacement[]? candidates)
    {
        if (candidates == null || candidates.Length != writes.Length) return false;
        try
        {
            for (int i = 0; i < writes.Length; i++)
                if (!writes[i].Matches(candidates[i])) return false;
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException) { return false; }
        for (int i = 0; i < writes.Length; i++) writes[i].Adopt(candidates[i]);
        return true;
    }

    private static void Persist(Replacement[] writes, Replacement[]? candidates = null)
    {
        if (writes.Length == 0) return;
        try
        {
            if (!Reuse(writes, candidates)) Prepare(writes);
            foreach (var file in writes) file.Publish();
        }
        finally
        {
            // WhenAll waits for every handle to close, even if one flush failed.
            foreach (var file in writes) file.Discard();
        }
    }

    private void EnsureCreated()
    {
        if (opened) return;
        if (!Directory.Exists(root))
        {
            // Publish all three empty records or none. A competing process
            // can only win the directory rename, never replace a live book.
            string stage = root + "." + Guid.NewGuid().ToString("N");
            Directory.CreateDirectory(Path.Combine(stage, "client"));
            Directory.CreateDirectory(Path.Combine(stage, "ledger"));
            using (File.Create(Path.Combine(stage, ".writer"))) { }
            Persist([Stage(stage, "ledger", new Book(0, [])),
                    Stage(stage, "credential", Ticket.Empty),
                    Stage(stage, "progress", Ticket.Empty)]);
            try { Directory.Move(stage, root); }
            catch (IOException) when (Directory.Exists(root)) { Directory.Delete(stage, recursive: true); }
        }
        opened = true;
    }

    // Build a fresh plan for the locked state, including its own ledger check.
    // A speculative image can only donate a file to this plan.
    private (Ticket, Replacement[]) Images(Book book, Ticket credential, Ticket progress,
                                            Ticket? send, Action<Book>? verified)
    {
        var writes = new List<Replacement>(5);
        if (send != null)
        {
            credential = send;
            writes.Add(Stage(root, "credential", send));
            book = book with { Requests = [.. book.Requests, send] };
            writes.Add(Stage(root, "ledger", book));
        }

        var answer = book.Last;
        if (answer.State == "pending")
        {
            answer = answer with { State = answer.Outcome };
            book.Requests[^1] = answer;
            var settled = book with { Balance = answer.State == "claimed" ? 1 : 0 };
            writes.Add(Stage(root, "ledger", settled, () =>
            {
                var committed = Read<Book>("ledger");
                committed.Check(answer, progress);
                if (committed.Last != answer) throw new InvalidDataException("Missing badge decision.");
                verified?.Invoke(committed);
            }));
        }
        if (progress != answer) writes.Add(Stage(root, "progress", answer));
        if (credential != answer) writes.Add(Stage(root, "credential", answer));
        return (answer, writes.ToArray());
    }

    internal PreparedClaim? PrepareClaim(int gems)
    {
        var book = snapshot;
        if (gems is < 6 or > 8 || book == null || book.Last.State is not ("unclaimed" or "rejected"))
            return null;
        var draft = new Ticket(Guid.NewGuid().ToString("N"), true, gems, Minimum, "pending");
        var (_, files) = Images(book, book.Last, book.Last, draft, null);
        try
        {
            Prepare(files);
            return new PreparedClaim(this, gems, draft.RequestId, files);
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or InvalidDataException)
        {
            foreach (var file in files) file.Discard();
            return null;
        }
    }

    internal BadgeResult ReadReceipt() => Resolve(null);
    internal BadgeResult Claim(int gems, PreparedClaim? draft = null)
    {
        if (gems is < 6 or > 8) throw new ArgumentOutOfRangeException(nameof(gems));
        var candidates = draft?.Take(this, gems);
        try { return Resolve(gems, candidates, candidates == null ? null : draft!.Id); }
        finally
        {
            if (candidates != null)
                foreach (var file in candidates) file.Discard();
        }
    }

    // A release on CLAIM can open one request. CHECK and startup can only
    // reconcile a previous delivery. Never retry a failed write as a new claim.
    private BadgeResult Resolve(int? gems, Replacement[]? candidates = null, string? id = null)
    {
        string request = "";
        try
        {
            EnsureCreated();
            using var writer = File.Open(Path.Combine(root, ".writer"), FileMode.Open,
                                          FileAccess.ReadWrite, FileShare.None);
            var credential = Read<Ticket>("credential");
            if (credential != Ticket.Empty && !credential.Valid) throw new InvalidDataException();
            request = credential.RequestId;
            var progress = Read<Ticket>("progress");
            if (progress != Ticket.Empty && (!progress.Valid || progress.State == "pending"))
                throw new InvalidDataException();
            if (request.Length == 0) request = progress.RequestId;
            var book = Read<Book>("ledger");
            book.Check(credential, progress);

            bool sent = gems.HasValue && credential.State != "pending" && book.Last.State is "unclaimed" or "rejected";
            if (!sent && book.Last.State != "pending" && credential == book.Last && progress == book.Last)
            {
                snapshot = book;
                return new(book.Last.State, request, book.Balance, book.Requests.Length, false);
            }

            Ticket? pending = null;
            if (sent)
            {
                request = id != null && !Array.Exists(book.Requests, t => t.RequestId == id)
                    ? id : Guid.NewGuid().ToString("N");
                pending = new Ticket(request, true, gems!.Value, Minimum, "pending");
            }
            // Unsent credentials roll back to Last. Delivered requests settle
            // with the terms recorded when they entered the ledger.
            var (answer, writes) = Images(book, credential, progress, pending, value => book = value);
            request = answer.RequestId;
            Persist(writes, sent ? candidates : null);
            snapshot = book;
            return new(answer.State, request, book.Balance, book.Requests.Length, sent && book.Balance == 1);
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or InvalidDataException or JsonException)
        {
            snapshot = null;
            return new("pending", request, -1, -1, false);
        }
    }
}
