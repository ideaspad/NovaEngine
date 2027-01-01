using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;
using System.Threading.Tasks;
using Nova.Application;

internal static class Program
{
    private static readonly string Pin = new('b', 64);
    private static readonly string Id = new('a', 32);
    private static readonly List<object> checks = [];
    private static readonly uint[] Words = [0,0,0,0,0,0,0,777,0,0, 0,0,0,0,0,0,0,777,0,0];
    private static readonly byte[] Pixels = [1,2,3,4,5,6,7,8];
    private static readonly int[] Mutable = [17];
    private static readonly Observation Snapshot = new(21, 8, new { value = Mutable }, [],
        new Decision("counter", "change", true, "", "local42", "sum", 16, 17, true));

    private static void Check(bool condition, string label)
    {
        if (!condition) throw new InvalidDataException(label);
        checks.Add(label);
    }
    private static void Reject<T>(Action act, string label) where T : Exception
    {
        try { act(); }
        catch (T) { checks.Add(label); return; }
        throw new InvalidDataException(label);
    }
    private static string Text(JsonElement row, string key) => row.GetProperty(key).GetString()!;
    private static string Raw(JsonElement row, string key) => row.GetProperty(key).GetRawText();

    private static ApplicationHistory Open(string dir,
        Func<(ulong, ulong, ulong, byte[])>? redraw, bool control = true, long budget = 4096) =>
        new(Id, Pin, new string('c', 64), new string('d', 64), dir, 2, 1, redraw, 7, 2, 3, control, budget);

    private static object Journal()
    {
        int calls = 0;
        var h = Open("images", () => { calls++; return (5, 9, 102, Pixels); });
        var rows = new List<JsonElement>();
        Check(Text(h.Query(1), "result") == "missing", "unknown sequence");
        Check(h.Record(3, 5, 9, 100, Snapshot with { Decision = null }, Words, Pixels).Length == 0 &&
              h.LatestSeq == 0, "no decision has no sequence");
        rows.AddRange(h.Record(4, 5, 9, 101, Snapshot, Words, Pixels, true, true));
        Mutable[0] = 999;
        Words[7] = 123;
        Check(rows.Count == 3 && Text(rows[^1], "event") == "disconnect" && h.LatestSeq == 1, "response lost");
        Check(Text(h.Capture(1), "reason") == "query_required" && calls == 0, "query before redraw");
        JsonElement query = h.Query(1);
        rows.Add(query);
        Check(query.GetProperty("state").GetProperty("state").GetProperty("value")[0].GetInt32() == 17 &&
              Raw(query.GetProperty("receipt"), "tags") == "[777,777]", "receipts have no borrowed data");
        Check(Text(query.GetProperty("receipt"), "readback") == "failed" &&
              !File.Exists("images/4.rgba") && calls == 0, "query did not recapture");
        JsonElement capture = h.Capture(1);
        rows.Add(capture);
        rows.Add(h.Query(1));
        rows.Add(h.Capture(1));
        Check(calls == 1 && File.ReadAllBytes("images/4.rgba").AsSpan().SequenceEqual(Pixels),
              "only one copy of the visible image");
        Check(Raw(rows[^1], "capture") == Raw(capture, "capture") &&
              Raw(rows[^2], "receipt") == Raw(query, "receipt"), "immutable supplement and failure");
        Check(h.LatestSeq == 1, "capture never advances sequence");
        var rejected = Snapshot with { Decision = Snapshot.Decision! with
            { Accepted = false, Reason = "changed", After = 16, Feedback = false, Request = "" } };
        JsonElement[] next = h.Record(5, 5, 9, 103, rejected, Words, Pixels);
        Check(next.Length == 3 && !next[^1].GetProperty("state").GetProperty("decision")
                  .GetProperty("accepted").GetBoolean(), "game refusal recorded");
        Check(Raw(h.Capture(1), "capture") == Raw(capture, "capture") && calls == 1,
              "cached supplement survives newer frame");
        Check(Text(h.Capture(2), "reason") == "unavailable" && calls == 1, "successful readback needs no redraw");
        h.Record(6, 5, 9, 104, Snapshot, Words, Pixels, true);
        h.Record(7, 5, 9, 105, Snapshot with { Decision = null }, Words, Pixels);
        JsonElement stale = h.Capture(3);
        Check(Text(stale, "reason") == "frame" && calls == 1, "animation expires failed receipt");
        for (ulong i = 8; i <= 36; i++) h.Record(i, 5, 9, 98 + i, Snapshot, Words, Pixels);
        Check(h.LatestSeq == 32 && Raw(h.Query(1), "receipt") == Raw(query, "receipt"), "exactly 32 retained");
        h.Record(37, 5, 9, 135, Snapshot, Words, Pixels);
        JsonElement evicted = h.Query(1);
        Check(Text(evicted, "reason") == "history" && Text(h.Capture(1), "reason") == "history"
              && calls == 1 && Text(h.Query(2), "phase") == "done", "eviction is not a new action");
        return new { h.Identity, rows, next, stale, evicted, h.LatestSeq, calls };
    }

    private static object Control()
    {
        int calls = 0;
        var initial = new ApplicationHistory(Id, Pin, Pin, Pin, "initial", 2, 1,
            () => { calls++; return (1, 1, 2, Pixels); });
        Check(!initial.SupportsCapture && Text(initial.Capture(1), "reason") == "read_only",
              "control must be explicitly granted");
        var observer = Open("observer", () => { calls++; return (1, 1, 2, Pixels); }, false);
        var observed = observer.Record(1, 1, 1, 1, Snapshot, Words, Pixels, true);
        JsonElement denied = observer.Capture(1);
        Check(observed.Length == 1 && Text(observed[0], "role") == "read" &&
              Text(denied, "result") == "denied" && !observer.SupportsCapture && calls == 0, "observer cannot redraw");
        var noDraw = Open("absent", null);
        noDraw.Record(1, 1, 1, 1, Snapshot, Words, Pixels, true);
        JsonElement absent = noDraw.Capture(1);
        Check(!noDraw.SupportsCapture && Text(absent, "reason") == "unavailable", "absent redraw capability");
        var low = Open("budget", () => { calls++; return (1, 1, 2, Pixels); }, budget: 8);
        low.Record(1, 1, 1, 1, Snapshot, Words, Pixels);
        JsonElement none = low.Record(2, 1, 1, 2, Snapshot, Words, Pixels)[^1];
        Check(!low.SupportsCapture && Text(none.GetProperty("receipt"), "readback") == "failed" &&
              !File.Exists("budget/2.rgba") && calls == 0, "session byte budget");
        return new { observed, denied, absent, none };
    }

    private static void Invalid()
    {
        var h = Open("invalid", null);
        Reject<ArgumentException>(() => new ApplicationHistory(Id, "wrong", Pin, Pin, "bad", 2, 1, null), "bad digest");
        Reject<ArgumentException>(() => new ApplicationHistory(new string('0', 32), Pin, Pin, Pin, "bad", 2, 1, null),
                                  "empty session");
        Reject<ArgumentException>(() => new ApplicationHistory(Id, Pin, Pin, Pin, "bad", 9000, 9000, null), "oversize image");
        Reject<InvalidOperationException>(() => Task.Run(() => h.Query(1)).GetAwaiter().GetResult(), "wrong thread");
        Reject<ArgumentOutOfRangeException>(() => h.Query(0), "no unbound current receipt");
        Reject<ArgumentOutOfRangeException>(() => h.Capture(1L << 53), "sequence exceeds exact numeric range");
        Reject<InvalidDataException>(() => h.Record(0, 1, 1, 1, Snapshot, Words, Pixels), "invalid presentation");
        Reject<InvalidDataException>(() => h.Record(1, 1, 1, 1, Snapshot, [1], Pixels), "short draw");
        Reject<InvalidDataException>(() => h.Record(2, 1, 1, 2, Snapshot, Words, [1]), "short image");
        Reject<InvalidDataException>(() => h.Record(3, 1, 1, 3, Snapshot with { State = new string('x', 65536) },
                                                Words, Pixels), "oversize state");
        File.WriteAllText("invalid/4.rgba", "old");
        JsonElement refused = h.Record(4, 1, 1, 4, Snapshot, Words, Pixels)[^1].GetProperty("receipt");
        Check(Text(refused, "readback") == "failed" && refused.GetProperty("storageFailure").GetBoolean() &&
              refused.GetProperty("file").ValueKind == JsonValueKind.Null, "existing image cannot prove readback");
        Check(h.LatestSeq == 1 && Text(h.Query(1), "phase") == "done" && File.ReadAllText("invalid/4.rgba") == "old",
              "no overwrite or erased business record");
        h.Record(5, 1, 1, 5, Snapshot, Words, Pixels);
        Reject<InvalidDataException>(() => h.Record(5, 1, 1, 6, Snapshot, Words, Pixels), "same frame");
        Reject<InvalidDataException>(() => h.Record(6, 1, 1, 5, Snapshot, Words, Pixels), "same completion");
        Check(h.LatestSeq == 2, "valid recovery after rejection");
        foreach (string name in new[] { "device", "epoch", "completion", "pixels", "exception" })
        {
            int calls = 0;
            var changed = Open(name, () =>
            {
                calls++;
                if (name == "exception") throw new IOException("deliberate lost capture");
                return (name == "device" ? 2UL : 1UL, name == "epoch" ? 2UL : 1UL,
                        name == "completion" ? 1UL : 2UL, name == "pixels" ? new byte[8] : Pixels);
            });
            changed.Record(1, 1, 1, 1, Snapshot, Words, Pixels, true);
            Check(Text(changed.Capture(1), "result") == "failed" &&
                  Text(changed.Capture(1), "result") == "failed" && calls == 1 &&
                  changed.Query(1).GetProperty("capture").ValueKind == JsonValueKind.Null &&
                  !File.Exists($"{name}/1.rgba"), $"redraw rejects {name}");
        }
    }

    // The common window fixture supplies the logical observations only.
    // Replace every synthetic command row with output from the actual bridge.
    private static void ProtocolFixture(string source)
    {
        var options = new JsonSerializerOptions(JsonSerializerDefaults.Web);
        JsonElement input = JsonSerializer.Deserialize<JsonElement>(File.ReadAllBytes(source));
        JsonElement start = input.GetProperty("start"), identity = start.GetProperty("identity");
        JsonElement at = input.GetProperty("release"), displayed = at.GetProperty("receipt");
        int width = start.GetProperty("logicalWidth").GetInt32(), height = start.GetProperty("logicalHeight").GetInt32();
        ulong device = displayed.GetProperty("device").GetUInt64(), epoch = displayed.GetProperty("epoch").GetUInt64();
        ulong completion = displayed.GetProperty("completion").GetUInt64();
        byte[] rgba = new byte[checked(width * height * 4)];
        int redraws = 0;
        var history = new ApplicationHistory(Text(identity, "session"), Text(identity, "buildId"),
            Text(identity, "contentRevision"), Text(start.GetProperty("host"), "moduleSha256"), source + ".images",
            width, height, () => { redraws++; return (device, epoch, completion + 1, rgba); },
            identity.GetProperty("runtimeId").GetInt64(), identity.GetProperty("generation").GetInt64(),
            identity.GetProperty("mountGeneration").GetInt64(), input.GetProperty("control").GetBoolean());
        var records = history.Record(at.GetProperty("number").GetUInt64(), device, epoch, completion,
            at.GetProperty("observation").Deserialize<Observation>(options)!,
            at.GetProperty("rows").Deserialize<uint[]>()!, rgba,
            displayed.GetProperty("readback").GetInt32() == 0, input.GetProperty("disconnect").GetBoolean());
        var queries = new List<JsonElement> { history.Query(history.LatestSeq) };
        if (displayed.GetProperty("readback").GetInt32() == 0)
        {
            queries.Add(history.Capture(history.LatestSeq));
            queries.Add(history.Query(history.LatestSeq));
        }
        Console.WriteLine(JsonSerializer.Serialize(new { history.Identity, history.LatestSeq, history.SupportsCapture,
                                                        records, queries, redraws }, options));
    }

    private static void Main(string[] args)
    {
        if (args.Length == 1) { ProtocolFixture(args[0]); return; }
        object journal = Journal();
        object control = Control();
        Invalid();
        Console.WriteLine(JsonSerializer.Serialize(new { journal, control, checks },
                                                  new JsonSerializerOptions(JsonSerializerDefaults.Web)));
    }
}
