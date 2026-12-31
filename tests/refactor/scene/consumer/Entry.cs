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

    // Check the ABI used by the installed CoreCLR host at compile time.
    internal static delegate* unmanaged[Cdecl]<nint, NovaLangGame*, uint> Entry => &Enter;
}
