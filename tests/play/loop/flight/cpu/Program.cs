#nullable enable
using System;
using System.IO;
using System.Text.Json;

namespace Live;

internal static partial class Checks
{
    private static string cases = null!;
    private static TextWriter trace = null!;

    private static void Main(string[] args)
    {
        cases = args[0];
        using var log = File.CreateText("commands.jsonl");
        trace = log;
        var results = new
        {
            direct = DirectFailure(),
            failures = FailedLoads(),
            races = CancelledLoads(),
            burst = Burst(),
            aborts = Aborts(),
            inputGate = InputGate(),
            handoffs = Handoffs(),
            deliveries = Deliveries(args[2]),
            routes = Routes(args[1])
        };
        File.WriteAllText("checks.json", JsonSerializer.Serialize(results,
            new JsonSerializerOptions(JsonSerializerDefaults.Web) { WriteIndented = true }) + "\n");
    }
}
