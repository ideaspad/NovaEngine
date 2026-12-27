using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.JavaScript;
using System.Runtime.Versioning;

[assembly: SupportedOSPlatform("browser")]

namespace Nova.Probe;

public static partial class BrowserEntry
{
    private static unsafe byte* scratch;

    public static int Main() => OperatingSystem.IsBrowser() && IntPtr.Size == 4 ? 0 : 1;

    [JSExport]
    public static string Frame()
    {
        // Include the shared sample's actual assertions and diagnostics in the browser receipt.
        var previous = Console.Out;
        var diagnostics = Console.Error;
        using var output = new StringWriter();
        try
        {
            Console.SetOut(output);
            Console.SetError(output);
            int result = Transport.Run();
            return result == 0 ? output.ToString() : $"failed ({result}) {output}";
        }
        catch (Exception error)
        {
            return $"failed ({error}) {output}";
        }
        finally
        {
            Console.SetOut(previous);
            Console.SetError(diagnostics);
        }
    }

    [JSExport]
    public static unsafe int Grow(int heapBytes)
    {
        if (scratch != null || heapBytes <= 0 || heapBytes > 256 * 1024 * 1024)
            return -1;
        try
        {
            // A contiguous block as large as the existing heap cannot fit without growth.
            scratch = (byte*)NativeMemory.Alloc((nuint)heapBytes);
            *scratch = 0xa5;
            return (int)scratch;
        }
        catch (OutOfMemoryException)
        {
            return -1;
        }
    }

    [JSExport]
    public static unsafe int Release()
    {
        if (scratch == null)
            return -1;
        int value = *scratch;
        NativeMemory.Free(scratch);
        scratch = null;
        return value;
    }
}
