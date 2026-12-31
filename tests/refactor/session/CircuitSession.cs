using System.Collections.Generic;
using Nova.Development;
using Nova.Gameplay;

namespace Desktop;

// Only the development copy opts into this partial. Observe the exact Board
// that consumed the key. Neither another puzzle nor sprite tags supply state.
internal sealed partial class Board
{
    private static readonly Dictionary<string, uint> Keys = new()
    {
        ["Left"] = 1, ["Right"] = 2, ["Up"] = 3, ["Down"] = 4, ["Z"] = 5, ["R"] = 6
    };

#if !NO_BUSINESS
#if FAIL_OBSERVATION_ONCE
    private bool missed;
#endif
    private static object? Read(Game2D game)
    {
        var board = (Board)game;
        Puzzle p = board.puzzle;
#if FAIL_OBSERVATION_ONCE
        if (!board.missed && p.Steps == 1)
        {
            board.missed = true;
            throw new System.InvalidOperationException("Missing observation after an executed update.");
        }
#endif
        if (p.Level != 1 || p.BoxCount != 1) return null;
        int[]? box = null, socket = null;
        for (int y = 0; y < Puzzle.Height; ++y)
        for (int x = 0; x < Puzzle.Width; ++x)
        {
            if (p.Box(x, y))
            {
                if (box != null) return null;
                box = [x, y];
            }
            if (p.Target(x, y))
            {
                if (socket != null) return null;
                socket = [x, y];
            }
        }
        if (box == null || socket == null) return null;
        return new
        {
            level = p.Level, player = new[] { p.PlayerX, p.PlayerY }, box, socket,
            steps = p.Steps, matched = p.Matched, won = p.Won
        };
    }
#endif

    public static int Main(string[] args) => ManagedSession.Run(args, () =>
        new ManagedFrame("Circuit", "level1", 960, 540, Keys, () => new Board(),
#if NO_BUSINESS
                         null));
#else
                         new ManagedQuery(["level", "player", "box", "socket", "steps", "matched", "won"], Read)));
#endif
}
