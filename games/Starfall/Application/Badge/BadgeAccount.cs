#nullable enable
using System;
using System.Collections.Generic;
using System.IO;
using System.Security.Cryptography;
using System.Text.Json;

namespace Project;

// One local player and activity. Negative balance means no authoritative answer.
internal readonly record struct BadgeResult(string Status, string RequestId, int Balance, int Requests, bool Credited);

internal sealed class BadgeAccount
{
    private const int Minimum = 6;
    private const int MaxBytes = 1 << 20;
    private readonly string root;
    private bool opened;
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

    private static void Write<T>(string directory, string kind, T data)
    {
        var bytes = Encode(kind, data);
        if (bytes.Length > MaxBytes) throw new InvalidDataException("Badge history full.");
        string path = Location(directory, kind);
        string temp = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
        using (var stream = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
        {
            stream.Write(bytes);
            stream.Flush(flushToDisk: true);
        }
        File.Move(temp, path, overwrite: true);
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
            Write(stage, "ledger", new Book(0, []));
            Write(stage, "credential", Ticket.Empty);
            Write(stage, "progress", Ticket.Empty);
            try { Directory.Move(stage, root); }
            catch (IOException) when (Directory.Exists(root)) { Directory.Delete(stage, recursive: true); }
        }
        opened = true;
    }

    internal BadgeResult ReadReceipt() => Resolve(null);
    internal BadgeResult Claim(int gems)
    {
        if (gems is < 6 or > 8) throw new ArgumentOutOfRangeException(nameof(gems));
        return Resolve(gems);
    }

    // A release on CLAIM can open one request. CHECK and startup can only
    // reconcile a previous delivery. Never retry a failed write as a new claim.
    private BadgeResult Resolve(int? gems)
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
            if (sent)
            {
                request = Guid.NewGuid().ToString("N");
                var ticket = new Ticket(request, true, gems!.Value, Minimum, "pending");
                Write(root, "credential", ticket);
                credential = ticket;
                book = book with { Requests = [.. book.Requests, ticket] };
                Write(root, "ledger", book);
            }

            // With the local inbox locked, absence is conclusive. An
            // interrupted, undelivered credential rolls back to Last. A
            // delivered request settles under its original conditions.
            var answer = book.Last;
            request = answer.RequestId;
            if (answer.State == "pending")
            {
                answer = answer with { State = answer.Outcome };
                book.Requests[^1] = answer;
                Write(root, "ledger", book with { Balance = answer.State == "claimed" ? 1 : 0 });
                book = Read<Book>("ledger");
                book.Check(answer, progress);
            }
            if (progress != answer) Write(root, "progress", answer);
            if (credential != answer) Write(root, "credential", answer);
            return new(answer.State, request, book.Balance, book.Requests.Length, sent && book.Balance == 1);
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or InvalidDataException or JsonException)
        {
            return new("pending", request, -1, -1, false);
        }
    }
}
