using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Nova.Gameplay;
using Nova.Language;

namespace Desktop;

public static unsafe class Game
{
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint Enter(nint bind, NovaLangGame* output) =>
        GameHost.Bind(bind, output, static () => new Board());
}

internal sealed class Board : Game2D
{
    private readonly Puzzle puzzle = new();
    private readonly Controls controls = new();
    private readonly VfxPool lights = new(16);
    private int poweredBoxes;
    private static readonly VfxStyle Glow = new(Texture: 14, Size: 18, Lifetime: .36f,
        StartColor: 0xffef9aff, EndColor: 0x40ffcd00, Speed: 160);

    public override void Update(ref GameFrame frame)
    {
        var view = new Viewport2D(frame.Width, frame.Height, 960, 540);
        int previous = puzzle.Level;
        controls.Update(ref frame, view, puzzle);
        lights.Update(Math.Min(.5f, frame.ElapsedNs * 1e-9f));
        if (previous != puzzle.Level || puzzle.Steps == 0)
        {
            lights.Reset();
            poweredBoxes = 0;
        }
        int active = 0;
        frame.Draw(90, 0, 0, frame.Width, frame.Height, 0x0e162aff);
        var ui = view.ToScreen;
        ui.Draw(ref frame, 91, 480, 270, 960, 540, texture: 15);
        var board = ui * Affine2D.Local(68, 90);
        for (int y = 0; y < Puzzle.Height; ++y)
        for (int x = 0; x < Puzzle.Width; ++x)
        {
            uint tile = puzzle.Wall(x, y) ? 2u : puzzle.Target(x, y) ? 3u : 1u;
            board.Draw(ref frame, (uint)(100 + y * Puzzle.Width + x), x * 60, y * 60, 60, 60, texture: tile);
        }
        for (int y = 0; y < Puzzle.Height; ++y)
        for (int x = 0; x < Puzzle.Width; ++x)
        {
            int id = puzzle.BoxId(x, y);
            if (id == 0) continue;
            bool powered = puzzle.Target(x, y);
            uint key = (uint)(10 + id);
            board.Draw(ref frame, key, x * 60, y * 60, 60, 60, texture: powered ? 6u : 5u, objectId: key);
            if (powered) active |= 1 << id;
            if (powered && (poweredBoxes & (1 << id)) == 0)
                lights.Burst(68 + x * 60, 90 + y * 60, 5, Glow);
        }
        poweredBoxes = active;
        board.Draw(ref frame, 1, puzzle.PlayerX * 60, puzzle.PlayerY * 60, 60, 60, texture: 4, objectId: 1);
        lights.Draw(ref frame, 300, 16, view.Scale, view.OffsetX, view.OffsetY);
        controls.Draw(ref frame, view, puzzle);
    }
}
