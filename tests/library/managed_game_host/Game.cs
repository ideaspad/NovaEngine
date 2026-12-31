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

internal sealed unsafe class Board : Game2D
{
    private readonly GameObject2D left = new(500) { Tag = 1, X = 24, Y = 64, Width = 32, Height = 32, Rgba = 0x56cfafff };
    private readonly GameObject2D right = new(uint.MaxValue, 1) { Tag = 2, X = 234, Y = 64, Width = 32, Height = 32, Rgba = 0xff853bff };
    private uint tick;

    [DllImport("nova_web_bridge", CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaGameDraw(NovaLangScope* scope, uint* words, uint count);

    // The SDK has already read the input. Exercise independent native checks
    // and require the regular managed submission to succeed in this same frame.
    private static void RejectInvalidWrites(NovaLangScope scope)
    {
        uint* batch = stackalloc uint[23];
        new Span<uint>(batch, 23).Clear();
        batch[0] = 0x4e470001;
        batch[2] = 2;
        if (NovaGameDraw(&scope, batch, 19) != (uint)NovaLangStatus.Incompatible)
            throw new Exception("old draw protocol");
        batch[0] = 0x4e470002;
        if (NovaGameDraw(&scope, batch, 19) != (uint)NovaLangStatus.Invalid)
            throw new Exception("old row stride");
        batch[21] = 2;
        if (NovaGameDraw(&scope, batch, 23) != (uint)NovaLangStatus.Invalid)
            throw new Exception("project slot overflow");
        batch[21] = 1;
        batch[12] = batch[22] = 500;
        if (NovaGameDraw(&scope, batch, 23) != (uint)NovaLangStatus.Invalid)
            throw new Exception("duplicate object identity");
        batch[22] = 0;
        batch[13] = 0x7f800000;
        if (NovaGameDraw(&scope, batch, 23) != (uint)NovaLangStatus.Invalid)
            throw new Exception("infinite transform");
    }

    public override void Update(ref GameFrame frame)
    {
        RejectInvalidWrites(frame.Session.Scope);
        ++tick;
        if (tick == 2) left.X += 4;
        if (tick == 3) right.X += 4;
        left.Texture = tick == 4 ? 1u : 0u;
        right.Texture = 1 - left.Texture;
        right.Visible = tick != 3;
        if (tick == 2) right.Draw(ref frame);
        left.Draw(ref frame);
        try
        {
            left.Draw(ref frame);
            throw new Exception("duplicate accepted");
        }
        catch (InvalidOperationException) { }
        try
        {
            frame.Draw(3, 0, 0, 1, 1, texture: 16);
            throw new Exception("texture overflow accepted");
        }
        catch (ArgumentOutOfRangeException) { }
        if (tick != 2) right.Draw(ref frame);
        if (!right.Visible)
            frame.Transform(2, 32, 0, right.X, 0, 32, right.Y, right.Rgba, texture: 1);
        if (frame.SpriteCount != 2 || frame.RemainingSprites != 126)
            throw new Exception("rejected draws consumed capacity");
    }
}
