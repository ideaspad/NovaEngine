using System;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.JavaScript;
using System.Runtime.Versioning;
using Nova.Language;
using Nova.Sample;

[assembly: SupportedOSPlatform("browser")]

namespace Nova.Web;

public static partial class Browser
{
    [DllImport("nova_web_bridge", CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaWebRun(nint entry);

    [DllImport("nova_web_bridge", CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaWebVectors(uint alterLast);

    [DllImport("nova_web_bridge", CallingConvention = CallingConvention.Cdecl)]
    private static extern nint NovaWebBinder();

    [DllImport("nova_web_bridge", CallingConvention = CallingConvention.Cdecl)]
    private static extern unsafe uint NovaWebOpacity(NovaLangScope* scope, NovaLangHaloToken* token,
                                                     float value, NovaLangHaloResult* result);

    private static unsafe bool ValidateLayout()
    {
        NovaLangHaloResult missing = default;
        uint invalid = NovaWebOpacity(null, null, 0.25f, &missing);
        if (invalid != (uint)NovaLangStatus.Invalid || missing.status != invalid) return false;
        nint address = NovaWebBinder();
        uint status = Native.Bind(address, out nint table, out uint badWord);
        if (status != 0 || table == 0 || badWord != uint.MaxValue)
        {
            Console.WriteLine($"BROWSER bind={status} badWord={badWord}");
            return false;
        }
        var bind = (delegate* unmanaged[Cdecl]<uint*, uint, NovaLangApi**, uint*, uint>)address;
        uint[] layout = Native.Layout();
        if (layout.Length != Native.WordCount) return false;
        fixed (uint* words = layout)
        {
            for (uint i = 0; i < Native.WordCount; ++i)
            {
                NovaLangApi* api = (NovaLangApi*)table;
                words[i] ^= 1;
                uint index = uint.MaxValue;
                status = bind(words, Native.WordCount, &api, &index);
                if (status != (uint)NovaLangStatus.Incompatible || api != null || index != i)
                    return false;
                words[i] ^= 1;
                status = bind(words, Native.WordCount, &api, &index);
                if (status != 0 || (nint)api != table || index != uint.MaxValue) return false;
            }
        }
        Console.WriteLine($"BROWSER rejected={layout.Length} recovered={layout.Length}");
        return true;
    }

    public static int Main()
    {
        if (IntPtr.Size != 4 || !OperatingSystem.IsBrowser()) return 1;
        if (!ValidateLayout()) return 2;
        Environment.SetEnvironmentVariable("NOVA_TEST_VECTORS", "/vectors.txt");
        Console.WriteLine($"BROWSER abi={Native.WordCount} build={Native.BuildId}");
        return 0;
    }

    [JSExport]
    public static unsafe int Frame(int mode)
    {
        if (NovaWebVectors(mode == 4 ? 1u : 0u) != 0) return -1;
        delegate* unmanaged[Cdecl]<nint, NovaLangGame*, uint> entry = mode switch
        {
            0 or 4 => &Game.Enter,
            1 => &Game.BadTable,
            2 => &Game.ThrowStart,
            3 => &Game.ThrowFrame,
            _ => null
        };
        return (int)NovaWebRun((nint)entry);
    }
}
