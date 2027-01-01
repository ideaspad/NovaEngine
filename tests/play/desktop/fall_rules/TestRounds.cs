#nullable enable
using System;
using System.IO;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using Desktop;
using Nova.Gameplay;
using Nova.Language;
using Project;

// One invocation plays one route or reads one previous result. The executable
// contains one actual account implementation, never a runtime rule selector.
internal static class TestRounds
{
    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame Frame(Session session, ulong now, ulong elapsed, ReadOnlySpan<uint> input,
                                          Span<uint> commands);

    private static object Render(BadgePanel panel, Simulation flight, ulong n, EdgeKind? edge)
    {
        uint[] input = [0x4e470002, 960, 540, 0, edge.HasValue ? 1u : 0u, 0, 0,
                        edge == EdgeKind.Capture ? 2u : 0u, 0, 256u + (uint)edge.GetValueOrDefault(), 1, 757, 366];
        uint[] rows = new uint[3 + 10 * GameFrame.MaxSprites];
        rows[0] = input[0];
        var frame = Frame(default, n * 10_000_000, 10_000_000, input, rows);
        new Hud().Draw(ref frame, new Viewport(960, 540), flight.Won ? Screen.Won : Screen.Lost, flight);
        panel.Update(ref frame, flight.Won, flight.Gems);
        panel.Presented(n);
        int stars = 0;
        uint face = 0;
        for (int i = 3; i < 3 + 10 * frame.SpriteCount; i += 10)
        {
            if (rows[i + 7] == 3406) face = rows[i + 6];
            if (rows[i + 7] is >= 3500 and <= 3511) ++stars;
        }
        string draws = Convert.ToHexStringLower(SHA256.HashData(MemoryMarshal.AsBytes(
            rows.AsSpan(0, 3 + 10 * frame.SpriteCount))));
        return new
        {
            face, stars, draws,
#if !NOVA_PACK_ONLY
            panel.Decision, panel.State,
#endif
        };
    }

    private static object Play(string save, string route, bool blockProgress)
    {
        var flight = new Simulation();
        for (int step = 0; step < 2500; ++step)
        {
            if (step < 2400 && step % 300 == 0) flight.Select(route[step / 300] == 'L' ? 0 : 1);
            flight.Step(.01f);
        }
        using var panel = new BadgePanel(save);
        var first = Render(panel, flight, 1, null);
        var pressed = Render(panel, flight, 2, EdgeKind.Capture);
        // On Windows this lets the release read progress but denies its atomic
        // replacement after the ledger writes. A new process must reconcile it.
        using var hold = blockProgress
            ? File.Open(Path.Combine(save, "badge", "client", "progress.json"),
                        FileMode.Open, FileAccess.Read, FileShare.Read)
            : null;
        var release = Render(panel, flight, 3, EdgeKind.Uncapture);
        var repeatDown = Render(panel, flight, 4, EdgeKind.Capture);
        var repeatUp = Render(panel, flight, 5, EdgeKind.Uncapture);
        return new { flight.Gems, flight.Won, flight.Score, flight.Lives, first, pressed, release, repeatDown, repeatUp };
    }

    private static void Main(string[] args)
    {
        object result;
        if (args[1] == "read")
        {
            var account = new BadgeAccount(args[0]);
            result = new[] { account.ReadReceipt(), account.ReadReceipt() };
        }
        else result = Play(args[0], args[1], args[2] == "hold");
        Console.WriteLine(JsonSerializer.Serialize(result, new JsonSerializerOptions(JsonSerializerDefaults.Web)));
    }
}
