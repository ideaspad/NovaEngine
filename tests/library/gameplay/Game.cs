using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Nova.Gameplay;
using Nova.Language;

namespace Desktop;

public static unsafe class Game
{
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint Enter(nint bind, NovaLangGame* output) =>
        GameHost.Bind(bind, output, static () => new Board());
}

internal sealed class Board : Game2D
{
    private readonly Player left = new(1, 24, 0x56cfafff);
    private readonly Player right = new(2, 234, 0xff853bff);

    public override void Update(ref GameFrame frame)
    {
        for (int i = 0; i < frame.EdgeCount; i++)
        {
            Edge edge = frame.ReadEdge(i);
            // Space requests a different asset catalog. A delayed publication
            // must not reset either player's position or lose this intention.
            if (edge.Kind == EdgeKind.Press && edge.Code == 0)
                frame.ContentVersion ^= 1;
            if (edge.HasPosition && edge.Kind == EdgeKind.Capture)
            {
                left.Touch(edge.X, edge.Y);
                right.Touch(edge.X, edge.Y);
            }
        }
        left.Draw(ref frame);
        right.Draw(ref frame);
    }
}
