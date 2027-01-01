using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;
using Nova.Play.Settlement;

internal static class Tests
{
    private static StarfallClaims Open(string root, Action<string>? checkpoint = null) =>
        new(root, "Starfall", "local-pilot", "trial", checkpoint);

    private static void Check(bool condition, string reason)
    {
        if (!condition) throw new InvalidDataException(reason);
    }

    private static void Reject(Action action, string code)
    {
        try { action(); }
        catch (InvalidDataException error) when (error.Message == code) { return; }
        throw new Exception("Expected " + code);
    }

    private static void Boundaries(string root)
    {
        // These are independent synthetic flight outcomes. flight/ exercises the simulation.
        foreach (var (won, gems, minimum, expected) in new[]
        {
            (false, 5, 6, "unclaimed"), (false, 5, 8, "unclaimed"),
            (true, 6, 6, "claimed"), (true, 7, 6, "claimed"), (true, 8, 6, "claimed"),
            (true, 6, 8, "rejected"), (true, 7, 8, "rejected"), (true, 8, 8, "claimed")
        })
        {
            var client = Open(Path.Combine(root, $"{gems}-{minimum}"));
            client.Initialize();
            var reply = client.Claim("first", won, gems, minimum);
            bool paid = expected == "claimed";
            Check(reply.State == expected && reply.Sent == won && reply.Stars == paid, "wrong outcome");
            Check(client.Audit() == new LedgerView(paid ? 1 : 0, won ? 1 : 0, won ? 1 : 0, paid),
                "wrong independent balance");
        }
    }

    private static void Duplicates(string root)
    {
        var client = Open(root);
        client.Initialize();
        Check(client.Claim("r1", true, 6, 8).State == "rejected", "expected refusal");
        Check(client.Claim("r2", true, 8, 8).Stars, "refusal consumed entitlement");
        var later = Open(root);
        var claimed = new ClaimView("claimed", "r2", true, false, false);
        Check(later.Claim("r1", true, 6, 8) == new ClaimView("rejected", "r1", false, false, false),
            "a newer victory replaced an earlier decision");
        Reject(() => later.Claim("r1", true, 8, 8), "request_conflict");
        Check(later.Read() == claimed && later.Replay("r1") == claimed && later.Replay("unknown") == claimed,
            "late callback changed client");
        Check(later.Claim("r3", true, 6, 6) == claimed && later.Claim("r2", true, 8, 8) == claimed,
            "another request paid again");
        Check(later.Audit() == new LedgerView(1, 2, 2, true), "duplicate ledger entry");
    }

    private static void LostReply(string root)
    {
        var client = Open(root, stage =>
        {
            if (stage == "after-settle") throw new EndOfStreamException();
        });
        client.Initialize();
        try { client.Claim("r1", true, 8, 8); }
        catch (EndOfStreamException) { }
        var events = new List<string>();
        var next = Open(root, events.Add);
        var pending = new ClaimView("pending", "r1", false, false, false);
        Check(next.Recover(false) == pending && next.Claim("r2", true, 8, 8) == pending &&
              next.Replay("r2") == pending && events.Count == 0, "pending request dispatched");
        var received = next.Audit();
        Check(received == new LedgerView(1, 1, 1, true), "missing durable outcome");
        Check(next.Recover(true) == new ClaimView("claimed", "r1", true, false, true), "query failed");
        Check(events.SequenceEqual(new[] { "query", "before-save", "after-save", "before-confirm", "after-confirm" }),
            "unexpected recovery commands");
        Check(!next.Replay("r1").Stars && next.Audit() == received, "reply emitted twice");
    }

    private static void RestoredCredential(string root, bool restoreRejection)
    {
        var events = new List<string>();
        var client = Open(root, events.Add);
        client.Initialize();
        var path = Path.Combine(root, "client", "credential.json");
        var empty = File.ReadAllBytes(path);
        client.Claim("r1", true, 6, 8);
        var stale = restoreRejection ? File.ReadAllBytes(path) : empty;
        client.Claim("r2", true, 8, 8);
        var latest = File.ReadAllBytes(path);
        File.WriteAllBytes(path, stale);
        events.Clear();
        var pending = new ClaimView("pending", "r2", false, false, false);
        Check(client.Read() == pending && client.Recover(false) == pending && client.Replay("r1") == pending &&
              client.Replay("r2") == pending && client.Claim("r3", true, 8, 6) == pending &&
              events.Count == 0 && File.ReadAllBytes(path).SequenceEqual(stale), "conflicting client history");
        var confirmed = new ClaimView("claimed", "r2", true, false, false);
        Check(client.Recover(true) == confirmed && client.Read() == confirmed &&
              events.SequenceEqual(new[] { "query", "before-confirm", "after-confirm" }) &&
              File.ReadAllBytes(path).SequenceEqual(latest) && client.Audit() == new LedgerView(1, 2, 2, true),
            "restored credential was not reconciled");
    }

    private static void Rollback(string root)
    {
        var client = Open(root);
        client.Initialize();
        var progress = Path.Combine(root, "client", "progress.json");
        var ledger = Path.Combine(root, "ledger", "ledger.json");
        var credential = Path.Combine(root, "client", "credential.json");
        var oldProgress = File.ReadAllBytes(progress);
        var oldLedger = File.ReadAllBytes(ledger);
        client.Claim("once", true, 6, 6);
        var saved = File.ReadAllBytes(progress);
        var paid = File.ReadAllBytes(ledger);
        var confirmed = File.ReadAllBytes(credential);
        File.WriteAllBytes(progress, oldProgress);
        Check(client.Recover(false).Claimed && File.ReadAllBytes(progress).SequenceEqual(oldProgress),
            "offline repair");
        Check(!client.Recover(true).Stars && File.ReadAllBytes(progress).SequenceEqual(saved),
            "progress not restored");
        File.WriteAllBytes(ledger, oldLedger);
        Reject(() => client.Recover(true), "invalid_ledger");
        Reject(() => client.Claim("new", true, 8, 8), "invalid_ledger");
        File.WriteAllBytes(ledger, paid);
        File.WriteAllBytes(credential, confirmed[..12]);
        Reject(() => client.Recover(true), "invalid_credential");
        Reject(client.Initialize, "already_initialized");
        Check(client.Audit().Balance == 1 && File.ReadAllBytes(credential).Length == 12, "damaged file reset");
        File.WriteAllBytes(credential, confirmed);
        Reject(() => new StarfallClaims(root, "Starfall", "other", "trial").Read(), "invalid_credential");
        Check(client.Read().Claimed && client.Audit().Requests == 1, "repair lost credit");
    }

    public static void Main(string[] args)
    {
        if (args.Length != 1 || Path.Exists(args[0])) throw new ArgumentException("Expected a fresh test directory");
        string root = Path.GetFullPath(args[0]);
        Boundaries(root);
        Duplicates(Path.Combine(root, "duplicates"));
        LostReply(Path.Combine(root, "lost"));
        Rollback(Path.Combine(root, "rollback"));
        RestoredCredential(Path.Combine(root, "empty"), false);
        RestoredCredential(Path.Combine(root, "rejected"), true);
        Console.WriteLine(JsonSerializer.Serialize(new { ok = true, boundaries = 8, sequences = 5 }));
    }
}
