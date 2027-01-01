using System;
using System.IO;
using System.Text.Json;

namespace Nova.Application;

// Independent CPU fixture. A positive number here tests the confirmation protocol, not GPU presentation.
public interface IApplication { int Evaluate(int input); }

internal static class Probe
{
    private static void Report(object data)
    {
        Console.WriteLine(JsonSerializer.Serialize(data));
        Console.Out.Flush();
    }

    private static int Main(string[] args)
    {
        try
        {
            string save = args[0];
            using var boot = BusinessBoot.Open(AppContext.BaseDirectory, save);
            if (args[1] == "bad-health") boot.Confirm(1);
            var game = boot.Create();
            int first = game.Evaluate(4);
            if (args[1] == "pause")
            {
                Report(new { ready = true, first, version = boot.Version });
                if (Console.ReadLine() != "resume") return 3;
            }
            if (args[1] != "unconfirmed") boot.Confirm(args[1] == "zero" ? 0UL : 1UL);
            if (args[1] == "duplicate") boot.Confirm(2);
            Report(new { ok = true, pid = Environment.ProcessId, first, second = game.Evaluate(4),
                         version = boot.Version, reason = boot.Recovery, module = boot.ModuleSha256 });
            return 0;
        }
        catch (Exception e)
        {
            Report(new { ok = false, error = e.Message });
            return 2;
        }
    }
}
