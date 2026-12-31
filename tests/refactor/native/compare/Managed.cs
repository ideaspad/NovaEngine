using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Nova.Gameplay;
using Nova.Language;

namespace Compare;

public static unsafe class Game
{
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint Enter(nint bind, NovaLangGame* output) =>
        GameHost.Bind(bind, output, static () => new Simulation());

    // Compile the exact unmanaged signature consumed by Nova::CoreClr.
    internal static delegate* unmanaged[Cdecl]<nint, NovaLangGame*, uint> Entry => &Enter;
}

internal sealed class Simulation : Game2D
{
    private uint state;

    public override void Update(ref GameFrame frame)
    {
        // This fixture uses the logical input width as the batch size.
        // The native comparison always renders to the same 64 x 48 target.
        uint count = frame.Width;
        if (count is not (3 or GameFrame.MaxSprites) || state == 0xffffff)
            throw new InvalidOperationException("Invalid comparison frame");

        ++state;
        for (uint i = 0; i < count; ++i)
        {
            uint id = i + 1;
            uint tag = (state << 8) | id;
            frame.Draw(tag, 2 + 12 * (i % 3) + (state % 2), 12, 36, 24, 0xffffff80, texture: 0, objectId: id);
        }
    }
}
