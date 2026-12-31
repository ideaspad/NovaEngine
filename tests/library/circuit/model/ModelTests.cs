using System;
using System.Collections.Generic;
using System.Numerics;

namespace Desktop;

internal static class ModelTests
{
    private static void Check(bool condition, string message)
    {
        if (!condition) throw new InvalidOperationException(message);
    }

    private const string Directions = "RLDU";
    private static readonly int[] Delta = [1, -1, 9, -9];
    private readonly record struct State(int Player, ulong Boxes);
    private readonly record struct Map(ulong Walls, ulong Targets);

    private static ulong Bit(int cell) => 1UL << cell;

    // Read public cells once for the solver. Keep the independent model in two
    // bit sets. A flood of one-cell moves counts walking as well as pushes.
    private static State Read(Puzzle puzzle, out Map map)
    {
        ulong walls = 0, targets = 0, boxes = 0;
        int ids = 0;
        for (int k = 0; k < 63; ++k)
        {
            int x = k % 9, y = k / 9;
            if (puzzle.Wall(x, y)) walls |= Bit(k);
            if (puzzle.Target(x, y)) targets |= Bit(k);
            if (x == 0 || x == 8 || y == 0 || y == 6)
                Check(puzzle.Wall(x, y), "open perimeter");
            int id = puzzle.BoxId(x, y);
            Check(id >= 0 && id <= puzzle.BoxCount && puzzle.Box(x, y) == (id != 0), "battery ID");
            if (id > 0)
            {
                Check((ids & (1 << id)) == 0, "duplicate ID");
                ids |= 1 << id;
                boxes |= Bit(k);
            }
        }
        int player = puzzle.PlayerY * 9 + puzzle.PlayerX;
        Check(puzzle.PlayerX is >= 1 and <= 7 && puzzle.PlayerY is >= 1 and <= 5, "player bounds");
        Check(((walls | boxes) & Bit(player)) == 0 && (walls & (targets | boxes)) == 0, "overlap");
        Check(BitOperations.PopCount(boxes) == puzzle.BoxCount && puzzle.BoxCount == puzzle.Level &&
              BitOperations.PopCount(targets) == puzzle.BoxCount, "box / socket count");
        Check(puzzle.Matched == BitOperations.PopCount(boxes & targets), "power count");
        Check(puzzle.Won == (boxes == targets) && puzzle.Complete == (puzzle.Won && puzzle.Level == 3),
              "win flags");
        map = new Map(walls, targets);
        return new State(player, boxes);
    }

    private static State Apply(State before, Map map, int delta)
    {
        int to = before.Player + delta;
        if ((map.Walls & Bit(to)) != 0) return before;
        if ((before.Boxes & Bit(to)) == 0) return before with { Player = to };
        ulong other = Bit(to + delta);
        if (((map.Walls | before.Boxes) & other) != 0) return before;
        return new State(to, before.Boxes ^ Bit(to) ^ other);
    }

    private static string Solve(State start, Map map)
    {
        var frontier = new Queue<(State, string)>();
        var visited = new HashSet<State> { start };
        frontier.Enqueue((start, ""));
        while (frontier.TryDequeue(out var item))
        {
            var (state, path) = item;
            if (state.Boxes == map.Targets) return path;
            for (int d = 0; d < 4; ++d)
            {
                State next = Apply(state, map, Delta[d]);
                if (visited.Add(next))
                    frontier.Enqueue((next, path + Directions[d]));
            }
        }
        throw new InvalidOperationException("unsolvable level");
    }

    private static bool Move(Puzzle puzzle, int offset) => puzzle.Move(offset % 9, offset / 9);

    private static void Verify(Puzzle puzzle, State expected, Map map, int steps)
    {
        Check(Read(puzzle, out Map actual) == expected && actual == map, "terrain or position mismatch");
        Check(puzzle.Steps == steps && puzzle.CanUndo == (steps > 0), "history mismatch");
    }

    private static void Replay(Puzzle puzzle, string path, State start, Map map)
    {
        State state = start;
        int steps = 0;
        foreach (char command in path)
        {
            Check(!puzzle.Won && !puzzle.Next(), "premature advance");
            int direction = Delta[Directions.IndexOf(command)];
            State next = Apply(state, map, direction);
            int id = puzzle.BoxId(next.Player % 9, next.Player / 9);
            Check(Move(puzzle, direction), "solution move rejected");
            Verify(puzzle, next, map, steps + 1);
            if (id != 0)
            {
                int to = next.Player + direction;
                Check(puzzle.BoxId(to % 9, to / 9) == id, "battery lost identity");
            }
            Check(puzzle.Undo(), "undo step");
            Verify(puzzle, state, map, steps);
            Check(puzzle.BoxId(next.Player % 9, next.Player / 9) == id, "identity after undo");
            Check(Move(puzzle, direction), "redo");
            state = next;
            ++steps;
        }
        Check(puzzle.Won && !puzzle.Move(-1, 0), "moves after victory");
        Verify(puzzle, state, map, steps);
    }

    // Sample rejected moves as well as solutions. Require both a blocked two-box
    // chain and pushing a battery off a live socket in the explored paths.
    private static bool blockedChain, leftTarget;

    private static void Explore(Puzzle puzzle, State start, Map map)
    {
        var random = new Random(739 + puzzle.Level);
        for (int run = 0; run < 100; ++run)
        {
            puzzle.Reset();
            State state = start;
            int steps = 0;
            for (int i = 0; i < 100 && !puzzle.Won; ++i)
            {
                int delta = Delta[random.Next(4)];
                State next = Apply(state, map, delta);
                if (next == state && (state.Boxes & Bit(state.Player + delta)) != 0 &&
                    (state.Boxes & Bit(state.Player + 2 * delta)) != 0)
                    blockedChain = true;
                if (((state.Boxes & ~next.Boxes) & map.Targets) != 0) leftTarget = true;
                Check(Move(puzzle, delta) == (next != state), "wrong move acceptance");
                if (state != next) ++steps;
                Verify(puzzle, next, map, steps);
                state = next;
            }
            while (puzzle.Undo()) --steps;
            Check(steps == 0, "incomplete undo");
            Verify(puzzle, start, map, 0);
        }
    }

    private static void Boundaries(Puzzle puzzle)
    {
        Check(!puzzle.Undo() && !puzzle.Move(0, 0) && !puzzle.Move(1, 1) &&
              !puzzle.Move(int.MinValue, 0) && !puzzle.Move(0, int.MaxValue), "invalid move");
        Check(puzzle.Wall(-1, 0) && puzzle.Wall(0, 7) && !puzzle.Box(9, 6) &&
              !puzzle.Target(int.MaxValue, 0), "outside playfield");
        for (int i = 0; i < 150; ++i)
            Check(puzzle.Move(-1, 0) && !puzzle.Move(-1, 0) && puzzle.Move(1, 0), "wall rejection");
        Check(puzzle.Steps == 300, "step count");
        for (int i = 0; i < 256; ++i) Check(puzzle.Undo(), "capacity");
        Check(!puzzle.Undo() && puzzle.Steps == 44 && puzzle.PlayerX == 2, "history eviction");
        Check(puzzle.Move(1, 0) && puzzle.Undo() && !puzzle.Undo(), "history branch");
        puzzle.Reset();
    }

    public static void Main()
    {
        var puzzle = new Puzzle();
        Check(Puzzle.Width == 9 && Puzzle.Height == 7 && Puzzle.LevelCount == 3, "layout");
        Boundaries(puzzle);
        int previous = 0;
        for (int level = 1; level <= 3; ++level)
        {
            Check(puzzle.Level == level && !puzzle.CanUndo && puzzle.Steps == 0, "start");
            State start = Read(puzzle, out Map map);
            string path = Solve(start, map);
            Check(path.Length > previous, "expected rising difficulty");
            previous = path.Length;
            Explore(puzzle, start, map);
            Replay(puzzle, path, start, map);
            puzzle.Reset();
            Verify(puzzle, start, map, 0);
            Replay(puzzle, path, start, map);
            Console.WriteLine($"level={level} shortest={path.Length} path={path}");
            Check(puzzle.Next() == (level < 3), "advance");
        }
        Check(blockedChain && leftTarget, "missing rule coverage");
        Check(puzzle.Complete, "campaign completion");
        puzzle.Restart();
        Check(puzzle.Level == 1 && !puzzle.CanUndo && puzzle.Steps == 0 && !puzzle.Won, "replay");
        Console.WriteLine("Circuit CPU rules passed");
    }
}
