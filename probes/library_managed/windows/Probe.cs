using System;
using System.IO;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Nova.Probe;

public static class WindowsEntry
{
    // One dispatch per host process. Borrow the module until this call returns.
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static int Enter()
    {
        try
        {
            Console.WriteLine($"Managed {RuntimeInformation.FrameworkDescription} {RuntimeInformation.ProcessArchitecture}");
            var assembly = typeof(WindowsEntry).Assembly;
            var directory = Path.GetDirectoryName(assembly.Location)!;
            nint module = NativeLibrary.Load(Path.Combine(directory, "nova_transport.dll"));
            try
            {
                NativeLibrary.SetDllImportResolver(assembly, (name, _, _) =>
                    name == "nova_transport" ? module : 0);
                return Transport.Run();
            }
            finally
            {
                NativeLibrary.Free(module);
            }
        }
        catch (Exception error)
        {
            Console.Error.WriteLine($"Managed entry failed {error.GetType().Name} 0x{error.HResult:X8}");
            return -1;
        }
    }
}
