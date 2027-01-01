#nullable enable
using System.Runtime.InteropServices;

namespace Nova.Application;

internal sealed partial class Surface
{
    private const string User = "user32.dll", Direct = "NovaSurface.dll";
    private const DllImportSearchPath LocalDll = DllImportSearchPath.AssemblyDirectory |
        DllImportSearchPath.System32 | DllImportSearchPath.UseDllDirectoryForDependencies;

    [DefaultDllImportSearchPaths(LocalDll)]
    [DllImport(Direct, ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint LiveOpen(nint hwnd, uint width, uint height,
        [MarshalAs(UnmanagedType.LPWStr)] string artDirectory,
        [MarshalAs(UnmanagedType.LPStr)] string compatibility,
        [MarshalAs(UnmanagedType.LPStr)] string deliverySha256, ulong firstGuid);

#if !NOVA_PACK_ONLY
    [DefaultDllImportSearchPaths(LocalDll)]
    [DllImport(Direct, ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint ViewImages([In] byte[] pngs, uint length);

    [DllImport(User, ExactSpelling = true, SetLastError = true)]
    private static extern bool SetWindowPos(nint hwnd, nint after, int x, int y, int width, int height, uint flags);

    [DllImport(User, ExactSpelling = true)]
    private static extern uint InSendMessageEx(nint reserved);

    [DllImport(User, ExactSpelling = true, CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool SetWindowTextW(nint hwnd, string value);
#endif

    [DllImport("kernel32.dll", ExactSpelling = true)]
    private static extern ulong GetTickCount64();

    // Both buffers are borrowed only for the synchronous native call.
    [DefaultDllImportSearchPaths(LocalDll)]
    [DllImport(Direct, ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint ViewDraw([In] ref uint rows, uint count, [Out] byte[] rgba,
                                        ulong bytes, out Receipt receipt);

    [DefaultDllImportSearchPaths(LocalDll)]
    [DllImport(Direct, ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint ViewBlit(nint hwnd, int width, int height, [In] byte[] bgra, int bytes);

    [DefaultDllImportSearchPaths(LocalDll)]
    [DllImport(Direct, ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint ViewClose();

    [UnmanagedFunctionPointer(CallingConvention.Winapi)]
    private delegate nint Procedure(nint hwnd, uint message, nuint key, nint data);

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct WindowClass
    {
        public uint Style;
        public nint Callback;
        public int ClassExtra, WindowExtra;
        public nint Instance, Icon, Cursor, Background, Menu;
        public string Name;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct Rect { public int Left, Top, Right, Bottom; }

    [StructLayout(LayoutKind.Sequential)]
    private struct Message
    {
        public nint Window;
        public uint Id;
        public nuint Key;
        public nint Data;
        public uint Time;
        public int X, Y;
        public uint Reserved;
    }

    [DllImport("kernel32.dll", ExactSpelling = true, SetLastError = true)]
    private static extern nint GetModuleHandleW(nint moduleName);

    [DllImport(User, ExactSpelling = true, SetLastError = true)]
    private static extern nint SetThreadDpiAwarenessContext(nint context);

    [DllImport(User, ExactSpelling = true, SetLastError = true)]
    private static extern bool SystemParametersInfoW(uint action, uint parameter, out Rect area, uint flags);

    [DllImport(User, ExactSpelling = true, SetLastError = true)]
    private static extern nint LoadCursorW(nint instance, nint cursor);

    [DllImport(User, ExactSpelling = true, SetLastError = true)]
    private static extern ushort RegisterClassW(ref WindowClass type);

    [DllImport(User, ExactSpelling = true, CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool UnregisterClassW(string name, nint instance);

    [DllImport(User, ExactSpelling = true, CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern nint CreateWindowExW(uint extended, string name, string title, uint style,
        int x, int y, int width, int height, nint parent, nint menu, nint instance, nint parameter);

    [DllImport(User, ExactSpelling = true)]
    private static extern bool ShowWindow(nint hwnd, int command);

    [DllImport(User, ExactSpelling = true, SetLastError = true)]
    private static extern bool DestroyWindow(nint hwnd);

    [DllImport(User, ExactSpelling = true, SetLastError = true)]
    private static extern bool GetClientRect(nint hwnd, out Rect area);

    [DllImport(User, ExactSpelling = true)]
    private static extern bool IsWindowVisible(nint hwnd);

    [DllImport(User, ExactSpelling = true)]
    private static extern bool IsIconic(nint hwnd);

    [DllImport(User, ExactSpelling = true)]
    private static extern nint GetForegroundWindow();

    [DllImport(User, ExactSpelling = true)]
    private static extern nint GetFocus();

    [DllImport(User, ExactSpelling = true)]
    private static extern nint GetCapture();

    [DllImport(User, ExactSpelling = true)]
    private static extern nint SetCapture(nint hwnd);

    [DllImport(User, ExactSpelling = true, SetLastError = true)]
    private static extern bool ReleaseCapture();

    [DllImport(User, ExactSpelling = true)]
    private static extern bool PeekMessageW(out Message message, nint hwnd, uint first, uint last, uint remove);

    [DllImport(User, ExactSpelling = true)]
    private static extern nint DispatchMessageW(ref Message message);

    [DllImport(User, ExactSpelling = true)]
    private static extern nint DefWindowProcW(nint hwnd, uint message, nuint key, nint data);
}
