// RFPORT-01. The installed Windows template compiles this ordinary game once.
using System;
using System.IO;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Runtime.Loader;
using Nova.Gameplay;
using Nova.Language;

namespace Desktop;

public static unsafe class Game
{
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint Enter(nint bind, NovaLangGame* output) =>
        GameHost.Bind(bind, output, static () => new RewardsBoard(),
                      static failure => Console.Error.WriteLine(failure.Detail));
}

internal sealed class RewardsBoard : Game2D
{
    private readonly Func<ulong, ulong, bool[]> evaluate;
    private bool[]? allowed;

    public RewardsBoard()
    {
        // The fixed loader and its public contract belong to the client. Only the
        // loader can choose the signed rule, once at the start of this game.
        string folder = Path.Combine(Path.GetDirectoryName(typeof(Game).Assembly.Location)!, "rules");
        var context = AssemblyLoadContext.Default;
        context.LoadFromAssemblyPath(Path.Combine(folder, "Binding.dll"));
        var loader = context.LoadFromAssemblyPath(Path.Combine(folder, "Host.dll"));
        var open = loader.GetType("Startup.Rewards", throwOnError: true)!.GetMethod("Open")!;
        evaluate = open.CreateDelegate<Func<Func<ulong, ulong, bool[]>>>()();
    }

    private static uint Color(bool eligible) => eligible ? 0x00ff00ffu : 0xff0000ffu;

    public override void Update(ref GameFrame frame)
    {
        bool refresh = allowed is null;
        for (int i = 0; i < frame.EdgeCount; ++i)
            if (frame.ReadEdge(i) is { Kind: EdgeKind.Press, Code: 2 }) refresh = true;
        if (refresh) allowed = evaluate(frame.Session.Scope.frameId, frame.TimeNs);

        // The center shows the ten-point decision. The four tiles show all scores.
        frame.Draw(1, 0, 0, frame.Width, frame.Height, Color(allowed![1]));
        float width = frame.Width / 4f;
        for (int i = 0; i < allowed.Length; ++i)
            frame.Draw((uint)i + 2, i * width, 0, width, frame.Height / 4f, Color(allowed[i]));
    }
}
