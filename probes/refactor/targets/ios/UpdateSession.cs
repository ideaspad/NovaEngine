using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using Startup;

namespace Nova.IosProbe;

// One instance per process. Scene reconnects only reattach the UI to this instance.
internal sealed class UpdateSession
{
    private readonly Guid boot = Guid.NewGuid();
    private readonly string host = Digest(typeof(UpdateSession).Assembly.Location);
    private readonly string binding = Digest(typeof(IRule).Assembly.Location);
    private readonly string content;
    private readonly string family;
    private readonly string os;
    private readonly string app;
    private readonly string documents;
    private readonly ActivationStore store;
    private readonly Launch selected;
    private readonly GameSession game;
    private readonly int[] points;
    private bool staged, background, resumed;

    internal bool Held { get; }
    internal bool CanStage => !staged && selected.Package.Version == "A";
    internal string Status { get; private set; } = "";

    private static string Digest(string path) =>
        Convert.ToHexStringLower(SHA256.HashData(File.ReadAllBytes(path)));

    internal UpdateSession(string bundle, string state, string documents, string family, string os, string app)
    {
        this.family = family;
        this.os = os;
        this.app = app;
        this.documents = Directory.CreateDirectory(documents).FullName;
        var data = File.ReadAllBytes(Path.Combine(bundle, "scores.json"));
        content = Convert.ToHexStringLower(SHA256.HashData(data));
        points = JsonSerializer.Deserialize<int[]>(data) ?? throw new InvalidDataException("scores");
        store = new ActivationStore(state, Path.Combine(bundle, "baseline"),
                                    path => VerifiedPackage.ReadCandidate(path, data), _ => { });
        selected = store.Select();
        game = new GameSession(selected, "");
        game.Initialize();
        var result = game.Step(points);
        if (selected.Attempt.HasValue)
        {
            var health = game.ReportHealth();
            // An explicitly signed probe release holds before the durable confirmation.
            // Terminate externally. Never run a fallback in this process.
            if (selected.Package.Version == "Trial")
            {
                Held = true;
                Record("held", result, "before-confirm");
                return;
            }
            store.Confirm(health);
        }
        Record("started", result);
    }

    private void Record(string kind, bool[] allowed, string? detail = null)
    {
        var line = JsonSerializer.Serialize(new
        {
            boot, pid = Environment.ProcessId, family, os, app,
            rid = RuntimeInformation.RuntimeIdentifier, runtime = Environment.Version.ToString(),
            dynamicSupported = RuntimeFeature.IsDynamicCodeSupported,
            dynamicCompiled = RuntimeFeature.IsDynamicCodeCompiled,
            host, binding, content, kind, detail, points, allowed,
            entry = "Business.Reward", module = selected.Package.Digest, version = selected.Package.Version,
            generation = selected.Generation, attempt = selected.Attempt, reason = selected.Reason
        });
        using (var log = new FileStream(Path.Combine(documents, "receipts.jsonl"),
                                        FileMode.Append, FileAccess.Write, FileShare.Read))
        {
            log.Write(System.Text.Encoding.UTF8.GetBytes(line + "\n"));
            log.Flush(flushToDisk: true);
        }
        Console.WriteLine(line);
        Status = $"{selected.Package.Version} · {kind} · 10 points: {allowed[1]}";
    }

    internal void Stage()
    {
        if (!CanStage) throw new InvalidOperationException("stage_unavailable");
        var incoming = Path.Combine(documents, "Candidates");
        void Reject(string name, string reason)
        {
            try { store.Stage(Path.Combine(incoming, name)); }
            catch (Exception error) when ((error is InvalidDataException or InvalidOperationException) &&
                                           error.Message == reason)
            {
                Record("rejected", game.Step(points), reason);
                return;
            }
            throw new InvalidOperationException("expected_rejection");
        }

        var retry = selected.Reason == "unconfirmed";
        if (retry) Reject("Trial", "quarantined");
        else
        {
            Reject("BadSignature", "signature");
            Reject("Missing", "missing_dependency");
        }
        var slot = store.Stage(Path.Combine(incoming, retry ? "B" : "Trial"));
        staged = true;
        Record("staged", game.Step(points), slot.Manifest);
    }

    internal void Background()
    {
        if (!staged || background) return;
        background = true;
        Record("background", game.Step(points));
    }

    internal void Resume()
    {
        if (!background || resumed) return;
        resumed = true;
        Record("resumed", game.Step(points));
    }
}
