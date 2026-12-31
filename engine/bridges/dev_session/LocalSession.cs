#if !NOVA_DEV_SESSION || NOVA_SHIPPING
#error Only include this adapter in a development host.
#endif
#nullable enable

using System;
using System.IO;
using System.IO.Pipes;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.Win32.SafeHandles;

namespace Nova.Development;

internal static class LocalSession
{
    private const int MaxLine = 4096;

    [DllImport("kernel32.dll", ExactSpelling = true, CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool GetNamedPipeClientComputerNameW(SafePipeHandle handle, StringBuilder name, uint length);

    private static bool IsLocal(NamedPipeServerStream pipe)
    {
        // A local connection returns ERROR_PIPE_LOCAL. A remote peer can
        // supply a computer name, so never authorize by comparing names.
        const int ErrorPipeLocal = 229;
        var machine = new StringBuilder(256);
        return !GetNamedPipeClientComputerNameW(pipe.SafePipeHandle, machine, (uint)machine.Capacity) &&
            Marshal.GetLastPInvokeError() == ErrorPipeLocal;
    }

    // A transport failure after dispatch must not skip collection of the
    // authoritative result. The next connection can query it without replay.
    private static bool Send(NamedPipeServerStream pipe, string message, CancellationToken limit)
    {
        try
        {
            byte[] bytes = Encoding.UTF8.GetBytes(message + "\n");
            pipe.WriteAsync(bytes.AsMemory(), limit).AsTask().GetAwaiter().GetResult();
            return true;
        }
        catch (Exception error) when (error is IOException or OperationCanceledException or InvalidOperationException)
        {
            return false;
        }
    }

    private static async Task Serve(NamedPipeServerStream pipe, CommandHistory history, CancellationToken stop)
    {
        using var limit = CancellationTokenSource.CreateLinkedTokenSource(stop);
        byte[] buffer = new byte[MaxLine], line = new byte[MaxLine];
        int used = 0;
        for (;;)
        {
            limit.CancelAfter(TimeSpan.FromMinutes(1));
            int count = await pipe.ReadAsync(buffer.AsMemory(), limit.Token);
            if (count == 0) return;
            for (int i = 0; i < count; ++i)
            {
                if (buffer[i] != '\n')
                {
                    if (used < MaxLine) line[used++] = buffer[i];
                    else used = MaxLine + 1;
                    continue;
                }
                if (stop.IsCancellationRequested) return;
                bool alive = true;
                string reply = used > MaxLine ? history.Invalid() :
                    history.Exchange(line.AsMemory(0, used), progress => alive = Send(pipe, progress, limit.Token));
                if (!alive || !Send(pipe, reply, limit.Token)) return;
                used = 0;
            }
        }
    }

    internal static async Task Run(string session, IObservedProject project, bool control)
    {
        if (!OperatingSystem.IsWindows() || !Console.IsInputRedirected || !Console.IsOutputRedirected)
            throw new InvalidOperationException("A Windows development launcher must own both pipes.");
        var history = new CommandHistory(session, project, control);
        string name = "nova-local-" + Guid.NewGuid().ToString("N");
        using var stop = new CancellationTokenSource();
        // The inherited stdin pipe belongs to the launching process. Closing it
        // ends the instance. A client dropping the named pipe only releases control.
        _ = Task.Run(() =>
        {
            try { using var input = Console.OpenStandardInput(); input.ReadByte(); }
            finally { stop.Cancel(); }
        });
        await using var pipe = new NamedPipeServerStream(name, PipeDirection.InOut, 1, PipeTransmissionMode.Byte,
            PipeOptions.Asynchronous | PipeOptions.CurrentUserOnly | PipeOptions.FirstPipeInstance, 8192, 65536);
        Console.WriteLine(history.Bootstrap(name));
        Console.Out.Flush();
        while (!stop.IsCancellationRequested)
        {
            bool accepted = false;
            try
            {
                await pipe.WaitForConnectionAsync(stop.Token);
                accepted = true;
                if (IsLocal(pipe)) await Serve(pipe, history, stop.Token);
            }
            catch (Exception error) when (error is IOException or OperationCanceledException) { }
            finally
            {
                history.Disconnect();
                if (accepted) pipe.Disconnect();
            }
        }
    }
}
