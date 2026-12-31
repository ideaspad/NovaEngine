#if !NOVA_DEV_SESSION || NOVA_SHIPPING
#error Only include the transaction history in a development host.
#endif
#nullable enable

using System;
using System.Collections.Generic;
using System.Text.Json;

namespace Nova.Development;

// The project owns commands, business rules and transport to the game.
// Its frame is an immutable submission receipt, never a pointer into the renderer.
internal sealed record Observation(JsonElement State, JsonElement Frame);

internal interface IObservedProject
{
    IReadOnlyList<string> Commands { get; }
    Observation Current { get; }
    Observation Execute(string command, Action dispatched);
    JsonElement Recapture(JsonElement original);
}

// Exactly one connection at a time, with a single pending command. Losing
// that connection cancels only the pending item, not an accepted operation.
internal sealed class CommandHistory(string session, IObservedProject project, bool control)
{
    private const int Protocol = 2, Limit = 32;
    private const long MaxSequence = (1L << 53) - 1;
    private readonly JsonElement target = project.Current.Frame;
    private readonly Dictionary<long, Entry> entries = new();
    private long last;
    private bool connected, faulted;
    private Entry? pending;

    private sealed class Entry(string command)
    {
        internal readonly string Command = command;
        internal string Phase = "queued", Reason = "none";
        internal Observation? Original;
        internal JsonElement? Supplement;

        internal void Cancel(string reason)
        {
            Phase = "cancelled";
            Reason = reason;
        }
    }

    private static long Number(JsonElement row, string key) =>
        row.TryGetProperty(key, out var n) && n.ValueKind == JsonValueKind.Number && n.TryGetInt64(out long value)
            ? value : -1;
    private static string? Text(JsonElement row, string key) =>
        row.TryGetProperty(key, out var value) && value.ValueKind == JsonValueKind.String ? value.GetString() : null;

    private bool SameTarget(JsonElement message) =>
        Text(message, "buildId") == Text(target, "build") &&
        Text(message, "contentRevision") == Text(target, "revision") &&
        Number(message, "runtimeId") == Number(target, "id") &&
        Number(message, "generation") == Number(target, "runtimeGeneration") &&
        Number(message, "mountGeneration") == Number(target, "mount");

    private string Reply(string op, long seq, string result, string reason, Entry? entry = null, string? pipe = null)
    {
        bool inspect = result == "ok" && (op == "hello" || (op == "query" && seq == 0));
        Observation? seen = inspect && !faulted ? project.Current : entry?.Original;
        string phase = entry?.Phase ?? "idle";
        string execution = phase switch
        {
            "done" => "applied",
            "running" or "unknown" => "unknown",
            _ => inspect ? "read" : "none"
        };
        return JsonSerializer.Serialize(new
        {
            protocol = Protocol, pipe, session, role = control ? "control" : "read",
            buildId = Text(target, "build"), contentRevision = Text(target, "revision"),
            runtimeId = Number(target, "id"), generation = Number(target, "runtimeGeneration"),
            mountGeneration = Number(target, "mount"),
            op, seq, result, reason, phase, execution, command = entry?.Command,
            capabilities = op == "hello" && inspect ? new { commands = project.Commands, control, history = Limit } : null,
            latestSeq = inspect ? (long?)last : null,
            business = seen == null ? "unknown" : "known",
            state = seen?.State, receipt = seen?.Frame,
            capture = op is "capture" or "query" ? entry?.Supplement : null
        });
    }

    internal string Bootstrap(string name) => Reply("endpoint", 0, "ok", "none", pipe: name);
    internal string Invalid() => Reply("invalid", 0, "invalid", "syntax");

    internal void Disconnect()
    {
        pending?.Cancel("disconnected");
        pending = null;
        connected = false;
    }

    internal string Exchange(ReadOnlyMemory<byte> line, Action<string> notify)
    {
        try
        {
            using var doc = JsonDocument.Parse(line, new JsonDocumentOptions { MaxDepth = 2 });
            var request = doc.RootElement;
            if (request.ValueKind != JsonValueKind.Object) return Invalid();
            HashSet<string> names = new(StringComparer.Ordinal);
            foreach (var p in request.EnumerateObject())
                if (!names.Add(p.Name)) return Invalid();
            string? op = Text(request, "op");
            long seq = Number(request, "seq");
            if (op == "hello")
            {
                if (names.Count != 3 || Number(request, "protocol") != Protocol)
                    return Reply(op, 0, "invalid", "protocol");
                if (Text(request, "session") != session) return Reply(op, 0, "expired", "session");
                if (connected) return Reply(op, 0, "conflict", "connected");
                connected = true;
                return Reply(op, 0, "ok", "none");
            }
            if (op is not ("submit" or "execute" or "query" or "cancel" or "capture") ||
                seq < (op == "query" ? 0 : 1) || seq > MaxSequence) return Invalid();
            if (!connected || Text(request, "session") != session) return Reply(op, seq, "expired", "session");
            if (!SameTarget(request)) return Reply(op, seq, "expired", "target");
            bool withCommand = op is "submit" or "execute";
            string? command = Text(request, "command");
            if (names.Count != (withCommand ? 9 : 8) || (withCommand && command == null)) return Invalid();
            if (op != "query" && !control) return Reply(op, seq, "denied", "read_only");
            if (seq == 0) return Reply(op, 0, faulted ? "failed" : "ok", faulted ? "unknown" : "none");

            if (!entries.TryGetValue(seq, out Entry? entry))
            {
                if (seq <= last) return Reply(op, seq, "expired", "history");
                if (op != "submit") return Reply(op, seq, "missing", "sequence");
                if (seq != last + 1) return Reply(op, seq, "conflict", "sequence");
                if (pending != null) return Reply(op, seq, "busy", "pending");
                if (faulted) return Reply(op, seq, "failed", "unknown");
                bool allowed = false;
                foreach (var name in project.Commands) allowed |= name == command;
                if (!allowed) return Reply(op, seq, "invalid", "command");
                pending = entry = new(command!);
                entries.Add(seq, entry);
                last = seq;
                entries.Remove(seq - Limit);
            }
            else if (withCommand && entry.Command != command)
                return Reply(op, seq, "conflict", "payload");

            switch (op)
            {
                case "execute" when entry.Phase == "queued":
                    pending = null;
                    entry.Phase = "running";
                    try
                    {
                        entry.Original = project.Execute(entry.Command, () => notify(Reply(op, seq, "ok", "none", entry)));
                        entry.Phase = "done";
                    }
                    catch (Exception error)
                    {
                        // A lost game response leaves the operation uncertain. Do not
                        // claim cancellation or start further business work on this instance.
                        Console.Error.WriteLine($"Game response unavailable: {error.GetType().Name}");
                        entry.Phase = "unknown";
                        entry.Reason = "unknown";
                        faulted = true;
                    }
                    break;
                case "cancel":
                    if (entry.Phase == "queued")
                    {
                        pending = null;
                        entry.Cancel("cancelled");
                    }
                    else if (entry.Phase != "cancelled") return Reply(op, seq, "conflict", "too_late");
                    break;
                case "capture" when !entry.Supplement.HasValue:
                    if (entry.Original == null || Text(entry.Original.Frame, "readback") != "failed")
                        return Reply(op, seq, "conflict", "unavailable");
                    if (faulted || Number(entry.Original.Frame, "frame") != Number(project.Current.Frame, "frame"))
                        return Reply(op, seq, "expired", "frame");
                    try { entry.Supplement = project.Recapture(entry.Original.Frame); }
                    catch (Exception error)
                    {
                        Console.Error.WriteLine($"Readback unavailable: {error.GetType().Name}");
                        return Reply(op, seq, "failed", "readback");
                    }
                    break;
            }
            return Reply(op, seq, entry.Phase == "unknown" ? "failed" : "ok", entry.Reason, entry);
        }
        catch (JsonException) { return Invalid(); }
    }
}
