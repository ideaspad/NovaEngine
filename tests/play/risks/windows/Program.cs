using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text.Json;
using Startup;

// PLRISK-01 only. Use the RFBOOT verifier, selector and game as built, with
// observable commit edges. The observer never supplies a selection or a score.
if (args.Length != 4) return 2;
string op = args[0], state = args[1], pause = args[2], input = args[3];
string install = AppContext.BaseDirectory;
byte[] content = File.ReadAllBytes(Path.Combine(install, "scores.json"));
using var scores = JsonDocument.Parse(content);
int[] points = scores.RootElement.EnumerateArray().Select(p => p.GetInt32()).ToArray();
var clock = Stopwatch.StartNew();

void Emit(string kind, Action<Utf8JsonWriter>? fields = null)
{
    using var data = new MemoryStream();
    using (var json = new Utf8JsonWriter(data))
    {
        json.WriteStartObject();
        json.WriteString("kind", kind);
        json.WriteNumber("pid", Environment.ProcessId);
        fields?.Invoke(json);
        json.WriteEndObject();
    }
    Console.WriteLine(System.Text.Encoding.UTF8.GetString(data.ToArray()));
}

void Edge(string edge)
{
    // On *.before/*.after the selector still holds writer.lock. In particular,
    // reject.before observes which journal survived a failed attempt write.
    Emit(edge, json =>
    {
        string path = Path.Combine(state, "selection.json");
        json.WritePropertyName("journal");
        if (File.Exists(path)) json.WriteRawValue(File.ReadAllBytes(path));
        else json.WriteNullValue();
    });
    if (pause == edge && Console.ReadLine() != "continue")
        throw new InvalidOperationException("stopped");
}

var store = new ActivationStore(state, Path.Combine(install, "baseline"),
                                path => VerifiedPackage.ReadCandidate(path, content), Edge);
try
{
    if (op == "stage")
    {
        var slot = store.Stage(input);
        Emit("staged", j => j.WriteString("manifest", slot.Manifest));
        return 0;
    }
    if (op != "boot") return 2;
    var launch = store.Select();
    var game = new GameSession(launch, "-");
    Emit("selected", j =>
    {
        j.WriteString("runtime", RuntimeEnvironment.GetRuntimeDirectory());
        j.WriteString("version", launch.Package.Version);
        j.WriteString("module", launch.Package.Digest);
        j.WriteString("reason", launch.Reason);
        j.WriteNumber("generation", launch.Generation);
        j.WriteString("attempt", launch.Attempt?.ToString());
    });
    game.Initialize();
    void Step()
    {
        bool[] allowed = game.Step(points);
        double elapsed = clock.Elapsed.TotalMilliseconds;
        using var process = Process.GetCurrentProcess();
        Emit("frame", j =>
        {
            j.WriteStartArray("allowed");
            foreach (bool decision in allowed) j.WriteBooleanValue(decision);
            j.WriteEndArray();
            j.WriteNumber("elapsedMs", elapsed);
            j.WriteNumber("peakBytes", process.PeakWorkingSet64);
        });
    }
    Step();
    if (launch.Attempt.HasValue)
    {
        var health = game.ReportHealth();
        Edge("healthy");
        store.Confirm(health);
    }
    if (pause == "hold")
    {
        Edge("hold");
        Step();
    }
    return 0;
}
catch (Exception error)
{
    Emit("error", j =>
    {
        j.WriteString("exception", error.GetType().Name);
        j.WriteString("reason", error.Message);
    });
    return 1;
}
