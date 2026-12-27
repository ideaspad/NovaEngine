using System;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.JavaScript;
using System.Runtime.Versioning;
using Desktop;
using Nova.Language;

[assembly: SupportedOSPlatform("browser")]

namespace Nova.Web;

public static partial class Render
{
    [DllImport("nova_web_bridge", CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaRenderStart(nint entry);

    [DllImport("nova_web_bridge", CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaRenderTick();

    [DllImport("nova_web_bridge", CallingConvention = CallingConvention.Cdecl)]
    private static extern unsafe uint NovaWebOpacity(NovaLangScope* scope, NovaLangHaloToken* token,
                                                    float value, NovaLangHaloResult* result);

    public static unsafe int Main()
    {
        if (IntPtr.Size != 4 || !OperatingSystem.IsBrowser()) return 1;
        NovaLangHaloResult missing = default;
        uint invalid = NovaWebOpacity(null, null, 0.25f, &missing);
        if (invalid != (uint)NovaLangStatus.Invalid || missing.status != invalid) return 2;
        Console.WriteLine($"GAME runtime={Environment.Version} arch={RuntimeInformation.ProcessArchitecture} build={Native.BuildId}");
        return 0;
    }

    [JSExport]
    public static unsafe int Start()
    {
        delegate* unmanaged[Cdecl]<nint, NovaLangGame*, uint> entry = &Game.Enter;
        return (int)NovaRenderStart((nint)entry);
    }

    [JSExport]
    public static int Tick() => (int)NovaRenderTick();
}
