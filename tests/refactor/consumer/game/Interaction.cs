#if !NOVA_PACK_ONLY
#nullable enable

using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Serialization;
using System.Threading;

internal static partial class Play
{
    private static readonly JsonSerializerOptions Evidence = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        IncludeFields = true,
        Converters = { new JsonStringEnumConverter() }
    };

    internal static void Exercise(string project, string output) =>
        WithSession(project, output, (session, panel) => session.Exercise(panel, Path.GetFullPath(output)));

    internal sealed partial class Session
    {
        private static void SendLine(object message)
        {
            Console.WriteLine(JsonSerializer.Serialize(message, Evidence));
            Console.Out.Flush();
        }

        // Only the driver writes the isolated project. One acknowledgement
        // authorizes one F5, and the loader still has to verify its own bytes.
        private string AwaitSave(string phase, Guid session)
        {
            SendLine(new { phase, session, pid = Environment.ProcessId, qpc = Stopwatch.GetTimestamp(),
                           revision = current.Digest });
            string line = Program.ReadCommand(display) ?? throw new EndOfStreamException($"Missing {phase} reply.");
            var reply = JsonElement.Parse(line, new JsonDocumentOptions { AllowDuplicateProperties = false });
            if (reply.ValueKind != JsonValueKind.Object || reply.EnumerateObject().Count() != 3 ||
                !reply.GetProperty("phase").ValueEquals(phase) || reply.GetProperty("session").GetGuid() != session ||
                reply.GetProperty("sha256").GetString() is not { Length: 64 } digest ||
                !digest.All(char.IsAsciiHexDigitLower))
                throw new InvalidDataException($"Invalid {phase} reply.");
            return digest;
        }

        internal void Exercise(Panel panel, string output)
        {
            var session = Guid.NewGuid();
            int pid = Environment.ProcessId;
            var inputs = new List<CounterInput>();
            var frames = new List<JsonElement>();
            var events = new List<object>();
            long originQpc = 0;
            uint targetUs = 0;
            deferResponses = true;

            void Record(string frame, string kind, ulong request, bool accepted, bool applied, string reason) =>
                events.Add(new { frame, kind, qpc = Stopwatch.GetTimestamp(), request, accepted, applied, reason });

            void Send(string frame, uint message, int x = 704, int y = 262)
            {
                var input = display.Send(message, x, y);
                if (input.Message != message || input.Injected != 1 || input.Serial != (ulong)inputs.Count + 1 ||
                    (message == KeyDown ? input.Key != x : input.X != x || input.Y != y))
                    throw new InvalidDataException($"Unexpected input during {frame}: {input}");
                inputs.Add(input);
                int prior = shop.Requests;
                if (!Input(panel, input)) throw new IOException("Unexpected close.");
                if (shop.Requests > prior)
                    Record(frame, "request", lastRequest, true, shop.Right.RequestId == lastRequest, "");
            }

            void Reply(string frame, ulong request, bool accepted)
            {
                bool outstanding = request != 0 && request == shop.Right.RequestId;
                bool granted = Respond(request, accepted);
                string reason = outstanding ? (accepted ? "" : "denied") :
                                request == lastRequest && shop.Right.Claimed ? "duplicate" : "stale";
                Record(frame, "response", request, accepted, granted, reason);
            }

            void Save(string name, uint elapsedUs = 0)
            {
                // A fixed simulation delta is independent of render or I/O latency.
                // Keep the actual QPC times even when a deadline was already missed.
                if (name != "birth") targetUs = checked(targetUs + elapsedUs);
                long waitStartQpc = Stopwatch.GetTimestamp();
                while (originQpc != 0 && Stopwatch.GetElapsedTime(originQpc).Ticks < targetUs * 10L)
                    Thread.Sleep(1);
                long qpc = Stopwatch.GetTimestamp();
                var render = CaptureFrame(panel, output, name, elapsedUs, shortReadback: name == "short",
                                          secondView: name == "second", redraw: name == "retry");
                var fault = reloadFault;
                // The next simulation step may reuse layout or effect buffers.
                // Freeze each observation before sending another input or reply.
                frames.Add(JsonSerializer.SerializeToElement(new
                {
                    name, inputCount = inputs.Count, eventCount = events.Count,
                    mode, pressed, hover, live, feedback, game = shop.Snapshot(),
                    revision = current.Digest, hashes = current.Hashes,
                    reads = name is "initial" or "edited" or "broken" or "repaired" ? loader.Reads : [],
                    fault = fault == null ? null : new { fault.Code, fault.File, fault.Path, fault.Offset },
                    request = lastRequest, pending = shop.Right.Pending, claimed = shop.Right.Claimed,
                    elapsedUs, originQpc, targetUs, waitStartQpc, qpc, render
                }, Evidence));
            }

            void ReloadAt(string phase, string frame)
            {
                string expected = AwaitSave(phase, session);
                var previous = current;
                Send(frame, KeyDown, (int)Reload, 0);
                bool applied = !ReferenceEquals(current, previous);
                Record(frame, "reload", 0, reloadFault == null, applied, reloadFault?.Code ?? "");
                if (phase == "broken" ? applied || reloadFault == null :
                    !applied || reloadFault != null || expected != current.Hashes["assets/scene.json"])
                    throw new InvalidDataException($"Reload did not match {phase}.");
                Save(frame);
            }

            Save("initial");
            Send("held", Down);
            Save("held");
            ReloadAt("save", "edited");
            Send("released", Up);
            Save("released");
            ReloadAt("broken", "broken");
            ReloadAt("repair", "repaired");

            Send("disabled-ready", KeyDown, 49, 0);
            Save("disabled-ready");
            Send("disabled", Down);
            Send("disabled", Up);
            Save("disabled");

            Send("denied-ready", KeyDown, 50, 0);
            Save("denied-ready");
            Send("denied-down", Down);
            Save("denied-down");
            Send("denied-pending", Up);
            Save("denied-pending");
            ulong rejected = lastRequest;
            Reply("denied", rejected, false);
            Save("denied");

            Send("ready", KeyDown, 51, 0);
            Save("ready");
            Reply("stale", rejected, true);
            Save("stale");
            Send("down", Down);
            Save("down");
            Send("pending", Up);
            ulong request = lastRequest;
            Reply("pending", rejected, true);
            Save("pending");
            originQpc = Stopwatch.GetTimestamp();
            Reply("birth", request, true);
            Save("birth", 1_000);
            Reply("duplicate", request, true);
            Save("duplicate");
            Save("sample", 125_000);
            Save("second");
            Save("short");
            Save("retry");
            Save("fade", 250_000);
            Save("boundary", 125_000);
            Save("expired", 1_000);

            const string file = "interaction.json";
            var report = JsonSerializer.SerializeToUtf8Bytes(new
            {
                schema = 1, pid, session, frequency = Stopwatch.Frequency,
                width = Display.Width, height = Display.Height, inputs, events, frames
            }, Evidence);
            using (var stream = new FileStream(Path.Combine(output, file), FileMode.CreateNew, FileAccess.Write))
                stream.Write(report);
            string sha256 = Convert.ToHexStringLower(SHA256.HashData(report));
            SendLine(new { phase = "done", session, pid, file, sha256 });
        }
    }
}
#endif
