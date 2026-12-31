using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Nova.Language;

internal static unsafe class Consumer
{
    private static nint api;
    private static Session previous;

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Visit(NovaLangScope* scope)
    {
        try
        {
            var session = new Session(api, *scope);
            Span<uint> output = stackalloc uint[] { 1, 2, 3, 4 };
            var bad = session.Batch([13, 17, 13, 16], output);
            if (bad.status != (uint)NovaLangStatus.Stale || bad.writtenCount != 0 ||
                !output.SequenceEqual([1u, 2u, 3u, 4u])) return 21;
            var good = session.Batch([13, 17], output);
            if (good.status != 0 || good.writtenCount != 1 || output[0] != 13 || output[1] != 17) return 22;
            Span<byte> utf8 = stackalloc byte[4];
            var text = session.CopyUtf8("星\0", utf8);
            if (text.status != 0 || text.writtenBytes != 4 || !utf8.SequenceEqual("星\0"u8)) return 23;
            if (previous.Scope.id != 0 && previous.RequestStop() != (uint)NovaLangStatus.Stale) return 24;
            previous = session;
            return session.RequestStop() == 0 ? 0u : 25u;
        }
        catch (Exception) { return 26; }
    }

    public static int Main(string[] args)
    {
        if (args.Length != 2 || Native.BuildId != args[1])
        {
            Console.Error.WriteLine("SDK build identity mismatch before binding");
            return 1;
        }
        nint host = NativeLibrary.Load(args[0]);
        try
        {
            if (Native.Bind(NativeLibrary.GetExport(host, "NovaLangBind"), out api, out _) != 0) return 2;
            var exercise = (delegate* unmanaged[Cdecl]<nint, delegate* unmanaged[Cdecl]<NovaLangScope*, uint>, uint>)
                NativeLibrary.GetExport(host, "Exercise");
            for (int i = 0; i < 2; ++i)
            {
                uint status = exercise(api, &Visit);
                if (status != 0) return (int)status;
            }
            Console.WriteLine($"installed-session build={Native.BuildId} sessions=2");
            return 0;
        }
        finally { NativeLibrary.Free(host); }
    }
}
