using System.Text.Json;
using Startup;

// Probe CLI only. Neither checkpoints nor fault controls ship in a game.
if (args.Length != 4) return 2;
string operation = args[0], root = args[1], stop = args[2], fault = args[3];
string install = AppContext.BaseDirectory;
byte[] content = File.ReadAllBytes(Path.Combine(install, "scores.json"));
int[] points = JsonSerializer.Deserialize<int[]>(content)!;

void Emit(object data) => Console.WriteLine(JsonSerializer.Serialize(data));
void Checkpoint(string point)
{
    if (point != stop) return;
    Emit(new { paused = point });
    if (Console.ReadLine() != "continue") throw new InvalidOperationException("stopped");
}

var store = new ActivationStore(root, Path.Combine(install, "baseline"),
                                path => VerifiedPackage.ReadCandidate(path, content), Checkpoint);
try
{
    if (operation == "stage")
    {
        var slot = store.Stage(fault);
        Emit(new { staged = slot.Manifest });
        return 0;
    }
    if (operation != "boot") return 2;
    var selected = store.Select();
    Checkpoint("selected");
    var game = new GameSession(selected, fault);
    game.Initialize();
    Checkpoint("initialized");
    var decisions = game.Step(points);
    Checkpoint("frame");
    if (selected.Attempt.HasValue)
    {
        var health = game.ReportHealth();
        Checkpoint("healthy");
        store.Confirm(health);
    }

    void Report() => Emit(new
    {
        version = selected.Package.Version, module = selected.Package.Digest, points,
        allowed = decisions, reason = selected.Reason, generation = selected.Generation,
        attempt = selected.Attempt, pid = Environment.ProcessId
    });
    Report();
    if (stop == "hold")
    {
        Checkpoint(stop);
        decisions = game.Step(points);
        Report();
    }
    return 0;
}
catch (Exception error)
{
    Emit(new { error = error.Message });
    return 1;
}
