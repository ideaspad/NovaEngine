using System;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.JavaScript;
using System.Runtime.Versioning;
using Desktop;
using Nova.Language;

[assembly: SupportedOSPlatform("browser")]

namespace Nova.Web;

public static partial class Browser
{
    private const string Bridge = "nova_web_bridge";

    [DllImport(Bridge, CallingConvention = CallingConvention.Cdecl)]
    private static extern int NovaWebStart(nint entry, int width, int height);

    [DllImport(Bridge, CallingConvention = CallingConvention.Cdecl)]
    private static extern int NovaWebState(int flags, int width, int height);

    [DllImport(Bridge, CallingConvention = CallingConvention.Cdecl)]
    private static extern int NovaWebInput(int kind, int code, int x, int y);

    [DllImport(Bridge, CallingConvention = CallingConvention.Cdecl)]
    private static extern int NovaWebTick(double milliseconds);

    [DllImport(Bridge, CallingConvention = CallingConvention.Cdecl)]
    private static extern int NovaWebStop();

#if NOVA_WEB_HALO
    // Mono builds the interpreter's calli table from retained P/Invoke signatures.
    // The installed SDK calls haloSetOpacity through a function pointer with a float argument.
    [DllImport(Bridge, CallingConvention = CallingConvention.Cdecl)]
    private static extern unsafe uint NovaWebOpacity(NovaLangScope* scope, NovaLangHaloToken* token,
                                                     float value, NovaLangHaloResult* result);

    [DynamicDependency(nameof(NovaWebOpacity))]
#endif
    public static int Main() => IntPtr.Size == 4 && OperatingSystem.IsBrowser() ? 0 : 1;

    [JSExport]
    public static unsafe int Start(int width, int height)
    {
        delegate* unmanaged[Cdecl]<nint, NovaLangGame*, uint> entry = &Game.Enter;
        return NovaWebStart((nint)entry, width, height);
    }

    [JSExport]
    public static int State(int flags, int width, int height) => NovaWebState(flags, width, height);

    [JSExport]
    public static int Input(int kind, int code, int x, int y) => NovaWebInput(kind, code, x, y);

    [JSExport]
    public static int Tick(double milliseconds) => NovaWebTick(milliseconds);

    [JSExport]
    public static int Stop() => NovaWebStop();
}
