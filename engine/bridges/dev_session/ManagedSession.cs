#if !NOVA_DEV_SESSION || NOVA_SHIPPING
#error Only include this adapter in a managed development host.
#endif
#nullable enable

using System;
using System.Collections.Generic;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace Nova.Development;

// A single local child process owns one game and accepts one inherited connection.
// The launcher grants control. Neither a JSON field nor a project detail can grant it.
internal sealed class ManagedSession(ManagedFrame game, bool control)
{
    private const int Protocol = 1, MaxLine = 4096, HistorySize = 32;
    private const long MaxSequence = (1L << 53) - 1;
    private readonly string session = Guid.NewGuid().ToString("N");
    private readonly string buildId = Identity();
    private long generation = 1, last;
    private bool connected, faulted;
    private readonly Queue<(Request Request, string Response)> history = new();

    private readonly record struct Request(string Op, long Seq, long Generation,
                                           string? Input = null, int? ElapsedNs = null, string? Start = null);

    private static string Identity()
    {
        using var stream = File.OpenRead(typeof(ManagedSession).Assembly.Location);
        return Convert.ToHexStringLower(SHA256.HashData(stream));
    }

    internal static int Run(string[] args, Func<ManagedFrame> create)
    {
        if (args is not (["--dev-session"] or ["--dev-session", "--allow-control"]) ||
            !Console.IsInputRedirected || !Console.IsOutputRedirected) return 2;
        using var input = new BufferedStream(Console.OpenStandardInput());
        using var output = new StreamWriter(Console.OpenStandardOutput(), new UTF8Encoding(false))
            { AutoFlush = true, NewLine = "\n" };
        Console.SetOut(Console.Error);
        var host = new ManagedSession(create(), args.Length == 2);
        byte[] line = new byte[MaxLine];
        int used = 0;
        for (;;)
        {
            int value = input.ReadByte();
            if (value < 0) return 0; // EOF discards an incomplete action, even if its JSON prefix was valid.
            if (value == '\n')
            {
                output.WriteLine(used > MaxLine ? host.Invalid() : host.Exchange(line.AsMemory(0, used)));
                used = 0;
            }
            else if (used < MaxLine) line[used++] = (byte)value;
            else used = MaxLine + 1;
        }
    }

    private string Reply(Request request, string result, string reason, string execution = "rejected")
    {
        bool hello = request.Op == "hello" && result == "ok";
        JsonElement? state = null;
        string observation = "not_requested";
        if (!hello && result == "ok")
        {
            // Observe after the operation. Its receipt must survive a failed observation.
            try
            {
                state = game.Observe();
                observation = state.HasValue ? "available" : game.CanObserve ? "unavailable" : "unregistered";
            }
            catch (Exception error)
            {
                observation = "failed";
                Console.Error.WriteLine($"Observation unavailable: {error.GetType().Name}");
            }
        }
        return JsonSerializer.Serialize(new
        {
            protocol = Protocol, op = request.Op, seq = request.Seq, session, buildId, generation,
            project = game.Project, role = control ? "control" : "read",
            capabilities = hello ? game.Describe(control) : null,
            frame = game.Number, timeNs = game.TimeNs, start = request.Start, input = request.Input,
            elapsedNs = request.ElapsedNs,
            result, reason, execution, observation, business = state.HasValue ? "known" : "unknown", state,
            hit = "unknown", presented = "unknown"
        });
    }

    private string Invalid() => Reply(new("invalid", 0, 0), "invalid", "syntax");

    private static string? Text(JsonElement root, string field) =>
        root.TryGetProperty(field, out JsonElement value) && value.ValueKind == JsonValueKind.String
            ? value.GetString() : null;

    private static long Integer(JsonElement root, string field) =>
        root.TryGetProperty(field, out JsonElement value) && value.ValueKind == JsonValueKind.Number &&
        value.TryGetInt64(out long number) ? number : -1;

    private string Exchange(ReadOnlyMemory<byte> line)
    {
        try
        {
            using JsonDocument doc = JsonDocument.Parse(line, new JsonDocumentOptions { MaxDepth = 2 });
            JsonElement root = doc.RootElement;
            if (root.ValueKind != JsonValueKind.Object) return Invalid();
            HashSet<string> fields = new(StringComparer.Ordinal);
            foreach (var property in root.EnumerateObject())
                if (!fields.Add(property.Name)) return Invalid();
            string? op = Text(root, "op");
            if (op == "hello")
            {
                Request hello = new("hello", 0, 0);
                if (fields.Count != 2 || Integer(root, "protocol") != Protocol)
                    return Reply(hello, "invalid", "protocol");
                if (connected) return Reply(hello, "conflict", "connected");
                connected = true;
                return Reply(hello, "ok", "none", "read");
            }
            if (op is not ("query" or "reset" or "step")) return Invalid();
            long seq = Integer(root, "seq");
            long version = Integer(root, "generation");
            if (seq is < 1 or > MaxSequence || version is < 1 or > MaxSequence) return Invalid();
            Request request = new(op, seq, version);
            if (!connected || Text(root, "session") != session) return Reply(request, "expired", "session");
            if (Text(root, "buildId") != buildId) return Reply(request, "expired", "build");
            if (op == "step")
            {
                long elapsed = Integer(root, "elapsedNs");
                if (fields.Count != 7 || Text(root, "input") is not string key ||
                    elapsed is < 0 or > ManagedFrame.MaxElapsedNs)
                    return Reply(request, "invalid", "arguments");
                request = request with { Input = key, ElapsedNs = (int)elapsed };
            }
            else if (op == "reset")
            {
                if (fields.Count != 6 || Text(root, "start") is not string start)
                    return Reply(request, "invalid", "arguments");
                request = request with { Start = start };
            }
            else if (fields.Count != 5) return Reply(request, "invalid", "arguments");
            return Process(request);
        }
        catch (JsonException) { return Invalid(); }
        catch (InvalidOperationException) { return Invalid(); } // Malformed UTF-8 or unpaired UTF-16 escapes.
    }

    private string Process(Request request)
    {
        if (request.Seq <= last)
        {
            foreach (var (saved, response) in history)
                if (saved.Seq == request.Seq)
                    return saved == request ? response : Reply(request, "conflict", "sequence");
            return Reply(request, "expired", "sequence");
        }
        last = request.Seq;
        string result = Apply(request);
        if (history.Count == HistorySize) history.Dequeue();
        history.Enqueue((request, result));
        return result;
    }

    private string Apply(Request request)
    {
        if (request.Generation != generation) return Reply(request, "expired", "generation");
        if (request.Op != "query" && !control) return Reply(request, "denied", "read_only");
        if (faulted && request.Op != "reset") return Reply(request, "failed", "reset_required");
        if (request.Op == "query") return Reply(request, "ok", "none", "read");
        try
        {
            if (request.Op == "reset")
            {
                if (request.Start != game.Start) return Reply(request, "invalid", "start");
                game.Reset();
                ++generation;
                faulted = false;
            }
            else
            {
                if (!game.Supports(request.Input!)) return Reply(request, "invalid", "input");
                game.Step(request.Input!, request.ElapsedNs!.Value);
            }
        }
        catch (Exception error)
        {
            faulted = true;
            Console.Error.WriteLine($"Game operation failed: {error.GetType().Name}");
            return Reply(request, "failed", "game", "unknown");
        }
        return Reply(request, "ok", "none", "applied");
    }
}
