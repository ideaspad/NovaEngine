using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;
using Desktop;
using Nova.Play.Settlement;

// Each worker has one operation, one private parent pipe and a disposable account.
internal static class Worker
{
    private static void Main(string[] args)
    {
        string token = args[0], op = args[1], requestId = args[2], cut = args[3], route = args[4];
        int minimum = int.Parse(args[5]);
        string activity = args[6];
        var events = new List<string>();
        object? battle = null;
        void Report(string status, object? view = null, string? error = null)
        {
            Console.WriteLine(JsonSerializer.Serialize(new
            {
                token, pid = Environment.ProcessId, op, status, events, activity, requestId, cut, battle, view, error
            }, JsonSerializerOptions.Web));
            Console.Out.Flush();
        }

        void Checkpoint(string stage)
        {
            events.Add(stage);
            if (stage != cut) return;
            Report("paused");
            Console.ReadLine(); // Parent holds stdin open until it terminates this process.
            throw new InvalidOperationException("Parent closed the checkpoint pipe.");
        }

        var client = new StarfallClaims(Path.GetFullPath("state"), "Starfall", "pilot-01", activity, Checkpoint);
        try
        {
            switch (op)
            {
                case "init":
                    client.Initialize();
                    Report("done", client.Read());
                    break;
                case "claim":
                    var sim = new Simulation();
                    foreach (char lane in route)
                    {
                        sim.Select(lane switch { 'L' => 0, 'R' => 1, _ => throw new ArgumentException("lane") });
                        sim.Step(3f);
                    }
                    sim.Step(1f);
                    battle = new { route, minimum, sim.Elapsed, sim.Gems, sim.Won, sim.Lives, sim.Shield };
                    if (!sim.Won) throw new InvalidOperationException("No victory.");
                    Report("done", client.Claim(requestId, sim.Won, sim.Gems, minimum));
                    break;
                case "offline": Report("done", client.Recover(false)); break;
                case "recover": Report("done", client.Recover(true)); break;
                case "replay": Report("done", client.Replay(requestId)); break;
                default: throw new ArgumentException("operation");
            }
        }
        catch (InvalidDataException ex)
        {
            Report("refused", error: ex.Message);
        }
    }
}
