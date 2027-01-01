// PLSTATE-01/02. A local test account and a synchronous, durable mock inbox.
// The caller supplies the original flight outcome and a test threshold.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text.Json;

namespace Nova.Play.Settlement;

public sealed record ClaimView(string State, string RequestId, bool Claimed, bool Sent, bool Stars);
public sealed record LedgerView(int Balance, int Requests, int Settled, bool Claimed);

public sealed class StarfallClaims
{
    private sealed record Ticket(string RequestId, bool Won, int Crystals, int Minimum, string State)
    {
        public static readonly Ticket Empty = new("", false, 0, 0, "unclaimed");
        public ClaimView View(bool sent = false, bool stars = false) =>
            new(State, RequestId, State == "claimed", sent, stars);

        public bool Valid() => !string.IsNullOrWhiteSpace(RequestId) && Won && Crystals >= 0 && Minimum > 0
            && (State == "pending" || State == (Crystals >= Minimum ? "claimed" : "rejected"));
    }

    private sealed record Book(int Balance, Ticket[] Requests)
    {
        public Ticket? Find(string id) => Array.Find(Requests, r => r.RequestId == id);

        public bool Valid()
        {
            var seen = new HashSet<string>(StringComparer.Ordinal);
            if (Requests == null) return false;
            foreach (var ticket in Requests)
                if (ticket == null || !ticket.Valid() || !seen.Add(ticket.RequestId)
                    || (ticket.State != "rejected" && ticket != Requests[^1])) return false;
            return Balance == (Requests.LastOrDefault()?.State == "claimed" ? 1 : 0);
        }
    }

    private sealed record Document<T>(int Version, string Kind, string App, string Player,
        string Activity, T Data, string Checksum);

    private static readonly JsonSerializerOptions Json = new() { PropertyNamingPolicy = JsonNamingPolicy.CamelCase };
    private readonly string root, app, player, activity;
    private readonly Action<string>? checkpoint;

    public StarfallClaims(string root, string app, string player, string activity, Action<string>? checkpoint = null)
    {
        if (new[] { root, app, player, activity }.Any(string.IsNullOrWhiteSpace))
            throw new ArgumentException("invalid_account");
        this.root = Path.GetFullPath(root);
        this.app = app;
        this.player = player;
        this.activity = activity;
        this.checkpoint = checkpoint;
    }

    private string Location(string kind) =>
        Path.Combine(root, kind == "ledger" ? "ledger" : "client", kind + ".json");

    private FileStream Writer(FileMode mode = FileMode.Open) =>
        new(Path.Combine(root, ".writer"), mode, FileAccess.ReadWrite, FileShare.None);

    private byte[] Encode<T>(string kind, T data)
    {
        var doc = new Document<T>(1, kind, app, player, activity, data, "");
        var checksum = Convert.ToHexStringLower(SHA256.HashData(JsonSerializer.SerializeToUtf8Bytes(doc, Json)));
        return JsonSerializer.SerializeToUtf8Bytes(doc with { Checksum = checksum }, Json);
    }

    private T Load<T>(string kind) where T : class
    {
        try
        {
            byte[] raw = File.ReadAllBytes(Location(kind));
            var value = JsonSerializer.Deserialize<Document<T>>(raw, Json)?.Data;
            if (value != null && raw.AsSpan().SequenceEqual(Encode(kind, value))) return value;
        }
        catch (Exception error) when (error is IOException or JsonException)
        {
            throw new InvalidDataException("invalid_" + kind, error);
        }
        throw new InvalidDataException("invalid_" + kind);
    }

    private void Store<T>(string kind, T data, string? stage = null)
    {
        if (stage != null) checkpoint?.Invoke("before-" + stage);
        string path = Location(kind);
        string temp = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
        using (var stream = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
        {
            stream.Write(Encode(kind, data));
            stream.Flush(flushToDisk: true);
        }
        File.Move(temp, path, overwrite: true);
        if (stage != null) checkpoint?.Invoke("after-" + stage);
    }

    public void Initialize()
    {
        Directory.CreateDirectory(root);
        if (Directory.EnumerateFileSystemEntries(root).Any())
            throw new InvalidDataException("already_initialized");
        using var writer = Writer(FileMode.CreateNew);
        Directory.CreateDirectory(Path.Combine(root, "client"));
        Directory.CreateDirectory(Path.Combine(root, "ledger"));
        Store("ledger", new Book(0, Array.Empty<Ticket>()));
        Store("credential", Ticket.Empty);
        Store("progress", Ticket.Empty);
    }

    private (Ticket Credential, Ticket Progress) Client()
    {
        var credential = Load<Ticket>("credential");
        var progress = Load<Ticket>("progress");
        if (credential != Ticket.Empty && !credential.Valid())
            throw new InvalidDataException("invalid_credential");
        if (progress != Ticket.Empty && (!progress.Valid() || progress.State == "pending"))
            throw new InvalidDataException("invalid_progress");
        return (credential, progress);
    }

    private Book Ledger(params Ticket[] known)
    {
        var book = Load<Book>("ledger");
        if (!book.Valid()) throw new InvalidDataException("invalid_ledger");
        // A restored empty ledger cannot erase an already recorded outcome.
        foreach (var ticket in known)
        {
            var match = book.Find(ticket.RequestId);
            if (ticket == Ticket.Empty || (match == null && ticket.State == "pending")) continue;
            if (match == null || (ticket.State == "pending" ? match with { State = "pending" } : match) != ticket)
                throw new InvalidDataException("invalid_ledger");
        }
        return book;
    }

    // Progress can lag behind a confirmed credential. The reverse indicates a
    // restored credential, not a fresh opportunity to request the same award.
    private static ClaimView Visible(Ticket credential, Ticket progress)
    {
        if (credential.State != "pending" && progress != credential &&
            (progress.State == "claimed" || credential == Ticket.Empty))
            return (progress with { State = "pending" }).View();
        return credential.View();
    }

    // Offline and audit reads intentionally have disjoint inputs.
    public ClaimView Read()
    {
        var (credential, progress) = Client();
        return Visible(credential, progress);
    }

    public LedgerView Audit()
    {
        var book = Ledger();
        return new LedgerView(book.Balance, book.Requests.Length,
            book.Requests.Count(r => r.State != "pending"), book.Balance == 1);
    }

    private Ticket Settle(Book book)
    {
        var ticket = book.Requests[^1];
        if (ticket.State != "pending") return ticket;
        bool awarded = ticket.Won && ticket.Crystals >= ticket.Minimum;
        var answer = ticket with { State = awarded ? "claimed" : "rejected" };
        book.Requests[^1] = answer;
        // The result and balance always share one atomic replacement.
        Store("ledger", book with { Balance = awarded ? 1 : 0 }, "settle");
        return answer;
    }

    private ClaimView Apply(Ticket credential, Ticket progress, Ticket answer, bool sent = false)
    {
        bool first = credential.State == "pending" && credential.RequestId == answer.RequestId;
        if (progress != answer) Store("progress", answer, "save");
        if (credential != answer) Store("credential", answer, "confirm");
        return answer.View(sent, first && answer.State == "claimed");
    }

    public ClaimView Claim(string requestId, bool won, int crystals, int minimum)
    {
        if (string.IsNullOrWhiteSpace(requestId) || crystals < 0 || minimum <= 0)
            throw new ArgumentException("invalid_request");
        using var writer = Writer();
        var (credential, progress) = Client();
        var visible = Visible(credential, progress);
        if (visible.State == "pending" && credential.State != "pending") return visible;
        var book = Ledger(credential, progress);
        var pending = new Ticket(requestId, won, crystals, minimum, "pending");
        var existing = book.Find(requestId) ?? (credential.RequestId == requestId ? credential : null);
        if (existing != null && existing with { State = "pending" } != pending)
            throw new InvalidDataException("request_conflict");
        if (credential.State == "pending") return credential.View();
        // A duplicate request gets its own original decision. A delayed UI
        // callback (Replay) must instead preserve the current client state.
        if (existing is { State: "rejected" }) return existing.View();
        if (!won || credential.State == "claimed") return credential.View();
        // Even restoring both client files cannot create a second eligible account.
        if (book.Requests.LastOrDefault() is { State: "claimed" or "pending" } latest)
            return latest.View();
        Store("credential", pending, "credential");
        var accepted = book with { Requests = [.. book.Requests, pending] };
        Store("ledger", accepted, "send");
        return Apply(pending, progress, Settle(accepted), sent: true);
    }

    public ClaimView Recover(bool online)
    {
        if (!online) return Read();
        using var writer = Writer();
        var (credential, progress) = Client();
        checkpoint?.Invoke("query");
        var book = Ledger(credential, progress);
        if (credential.State == "pending" && book.Find(credential.RequestId) == null)
        {
            // This fixture has a single synchronous durable inbox. Under the
            // writer lock, a valid inbox can establish non-delivery.
            checkpoint?.Invoke("not-sent");
            if (book.Requests.Length == 0)
            {
                Store("credential", Ticket.Empty);
                return Ticket.Empty.View();
            }
        }
        if (book.Requests.Length == 0) return credential.View();
        return Apply(credential, progress, Settle(book));
    }

    public ClaimView Replay(string requestId)
    {
        using var writer = Writer();
        var (credential, progress) = Client();
        if (credential.State != "pending" || credential.RequestId != requestId) return Visible(credential, progress);
        var answer = Ledger(credential, progress).Requests.LastOrDefault();
        return answer is { State: "claimed" or "rejected" } && answer.RequestId == requestId
            ? Apply(credential, progress, answer)
            : credential.View();
    }
}
