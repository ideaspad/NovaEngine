using System;
using System.Runtime.CompilerServices;
using Nova.Gameplay;

static class Program
{
    private static readonly UiButton Back = new(1, new(0, 0, 40, 30));
    private static readonly UiButton Front = new(2, new(10, 5, 20, 20));

    private static void Check(bool condition, [CallerLineNumber] int line = 0)
    {
        if (!condition) throw new Exception($"UI assertion on line {line}");
    }

    private static void Invalid(Action action)
    {
        try { action(); }
        catch (ArgumentException) { return; }
        throw new Exception("Invalid input accepted");
    }

    private static GameFrame Frame(ulong captured, params Edge[] edges) => Surface(960, 540, captured, edges);

    private static GameFrame Surface(uint width, uint height, ulong captured, params Edge[] edges)
    {
        uint[] words = new uint[9 + 4 * 64];
        words[1] = width;
        words[2] = height;
        words[4] = (uint)edges.Length;
        words[7] = (uint)captured;
        words[8] = (uint)(captured >> 32);
        for (int i = 0; i < edges.Length; ++i)
        {
            Edge e = edges[i];
            int k = 9 + i * 4;
            words[k] = (uint)e.Kind | (e.HasPosition ? 256u : 0u) | (e.Injected ? 512u : 0u);
            words[k + 1] = e.Code;
            words[k + 2] = unchecked((uint)e.X);
            words[k + 3] = unchecked((uint)e.Y);
        }
        return new(default, 100, 10, words, new uint[3 + GameFrame.MaxSprites * 10]);
    }

    private static Edge Down(int x, int y, uint code = 1) => new(EdgeKind.Capture, code, true, x, y, false);
    private static Edge Up(int x, int y, uint code = 1) => new(EdgeKind.Uncapture, code, true, x, y, false);

    private static void Gesture()
    {
        var ui = new UiContext();
        var peer = new UiContext();
        var frame = Frame(2, Down(10, 5), new Edge(EdgeKind.Press, 1, false, 0, 0, false));
        ui.Update(ref frame, [Back, Front]);
        Check(ui.Held(2) && !ui.Held(1) && !ui.Clicked(2) && !peer.Held(2));
        Check(ui.Consumed(0) && !ui.Consumed(1));
        frame = Frame(2);
        ui.Update(ref frame, [Back, Front]);
        Check(ui.Held(2));
        frame = Frame(0, Up(29, 24));
        ui.Update(ref frame, [Back, Front]);
        Check(ui.Consumed(0) && !ui.Held(2) && ui.Clicked(2) && !ui.Clicked(1));
        frame = Frame(0, Down(10, 5), Up(30, 24), Down(-1, 0), Up(10, 5));
        ui.Update(ref frame, [Back, Front]);
        Check(!ui.Clicked(2) && !ui.Clicked(1) && ui.Consumed(1) && !ui.Consumed(2) && !ui.Consumed(3));
        frame = Frame(0, Down(10, 5), Up(10, 5));
        ui.Update(ref frame, [Back, Front with { Enabled = false }]);
        Check(!ui.Clicked(2) && !ui.Clicked(1) && ui.Consumed(0) && ui.Consumed(1));
        frame = Frame(0, Down(12, 7), Up(12, 7) with { HasPosition = false });
        ui.Update(ref frame, [Front]);
        Check(!ui.Clicked(2) && ui.Consumed(1));
        frame = Frame(0, Down(120, 20), Up(120, 20));
        ui.Update(ref frame, [Front], scale: 2, offsetX: 100, offsetY: 10);
        Check(ui.Clicked(2));
        ui.Reset();
        Check(!ui.Clicked(2));
        Invalid(() => ui.Consumed(0));
    }

    private static void Cancellation()
    {
        var ui = new UiContext();
        var frame = Frame(2, Down(11, 5));
        ui.Update(ref frame, [Front]);
        frame = Frame(2);
        ui.Update(ref frame, []);
        Check(!ui.Held(2));
        frame = Frame(0, Up(11, 5));
        ui.Update(ref frame, [Front]);
        Check(ui.Consumed(0) && !ui.Clicked(2));
        frame = Frame(2, Down(11, 5));
        ui.Update(ref frame, [Front]);
        frame = Frame(0); // focus loss cleared captured bits
        ui.Update(ref frame, [Front]);
        Check(!ui.Held(2));
        frame = Frame(0, Up(11, 5));
        ui.Update(ref frame, [Front]);
        Check(!ui.Clicked(2) && !ui.Consumed(0));
    }

    private static void Limits()
    {
        var ui = new UiContext();
        var edges = new Edge[64];
        edges[0] = Down(11, 5, 63);
        edges[62] = Down(1, 1);
        edges[63] = Up(1, 1) with { Injected = true };
        var frame = Frame(1UL << 63, edges);
        ui.Update(ref frame, [Back, Front]);
        Check(ui.Held(2) && ui.Clicked(1) && ui.Consumed(63) && !ui.Consumed(1));
        Invalid(() => ui.Consumed(64));
        Invalid(() => { var f = Frame(0); ui.Update(ref f, [Back, Back]); });
        Invalid(() => { var f = Frame(0); ui.Update(ref f, [default]); });
        Invalid(() => { var f = Frame(0); ui.Update(ref f, [Back], scale: 0); });
        Check(ui.Held(2) && ui.Clicked(1));
        frame = Frame(0, Up(11, 5, 63));
        ui.Update(ref frame, [Back, Front]);
        Check(ui.Clicked(2) && !ui.Clicked(1));
    }

    private static void LayoutChanges()
    {
        var ui = new UiContext();
        var frame = Frame(2, Down(18, 12));
        ui.Update(ref frame, [Front]);
        // Still the same target ID and hit point, but this is a different surface.
        frame = Surface(540, 960, 0, Up(18, 12), Down(17, 12), Up(17, 12));
        ui.Update(ref frame, [Front]);
        Check(ui.Consumed(0) && ui.Consumed(1) && ui.Consumed(2) && ui.Clicked(2));
        Check(ui.ClickedButton(0) == 0 && ui.ClickedButton(1) == 0 && ui.ClickedButton(2) == 2);
        frame = Frame(2, Down(18, 12));
        ui.Update(ref frame, [Front]);
        frame = Surface(540, 960, 0, Up(18, 12));
        ui.Update(ref frame, [Front]);
        Check(ui.Consumed(0) && !ui.Clicked(2));

        frame = Frame(2, Down(18, 12));
        ui.Update(ref frame, [Front]);
        frame = Frame(0, Up(18, 12));
        ui.Update(ref frame, [Front], scale: 1.25f, offsetX: 2);
        Check(ui.Consumed(0) && !ui.Clicked(2));

        frame = Frame(2, Down(18, 12));
        ui.Update(ref frame, [Front]);
        frame = Frame(0, Up(18, 12));
        ui.Update(ref frame, [Front with { Bounds = new(12, 5, 20, 20) }]);
        Check(ui.Consumed(0) && !ui.Clicked(2));

        // A partially visible control must not activate outside the render target.
        frame = Frame(0, Down(959, 4), Up(960, 4));
        ui.Update(ref frame, [new UiButton(3, new(945, 0, 30, 20))]);
        Check(ui.Consumed(1) && !ui.Clicked(3));
    }

    private static void Overlays()
    {
        var ui = new UiContext();
        var frame = Frame(3, Down(15, 10, 0), Down(3, 3));
        ui.Update(ref frame, [Back]);
        // A disabled overlay occludes only pointer 0. Removing it cannot
        // reinstate an old press even though the underlying ID never left.
        frame = Frame(3);
        ui.Update(ref frame, [Back, Front with { Enabled = false }]);
        Check(ui.Held(1) && !ui.Held(2));
        frame = Frame(2, Up(15, 10, 0));
        ui.Update(ref frame, [Back]);
        Check(ui.Consumed(0) && !ui.Clicked(1) && ui.Held(1));
        frame = Frame(0, Up(3, 3));
        ui.Update(ref frame, [Back]);
        Check(ui.Clicked(1) && !ui.Held(1));

        frame = Frame(2, Down(15, 10));
        ui.Update(ref frame, [Front]);
        frame = Frame(2);
        ui.Update(ref frame, [Front with { Enabled = false }]);
        Check(!ui.Held(2));
        frame = Frame(0, Up(15, 10));
        ui.Update(ref frame, [Front]);
        Check(ui.Consumed(0) && !ui.Clicked(2));
    }

    private static void OrderedInput()
    {
        var ui = new UiContext();
        // Two fingers start on different buttons. The second completes two
        // gestures before the first releases. Preserve the intervening key.
        var frame = Frame(0, Down(15, 10, 63), Down(1, 1, 0), Up(1, 1, 0),
                          new Edge(EdgeKind.Release, 0, false, 0, 0, false),
                          Down(1, 1, 0), Up(1, 1, 0), Up(15, 10, 63));
        ui.Update(ref frame, [Back, Front]);
        Check(ui.Clicked(1) && ui.Clicked(2) && !ui.Held(1) && !ui.Held(2));
        uint[] expected = [0, 0, 1, 0, 0, 1, 2];
        for (int i = 0; i < expected.Length; ++i)
        {
            Check(ui.Consumed(i) == (i != 3));
            Check(ui.ClickedButton(i) == expected[i]);
        }
        Invalid(() => ui.ClickedButton(-1));
        Invalid(() => ui.ClickedButton(expected.Length));

        // An application can close and reopen an identical modal between frames.
        frame = Frame(2, Down(1, 1, 0), Up(1, 1, 0), Down(15, 10));
        ui.Update(ref frame, [Back, Front]);
        Check(ui.Held(2) && ui.ClickedButton(2) == 0);
        ui.CancelCaptures();
        Check(!ui.Held(2) && ui.Consumed(2) && ui.ClickedButton(1) == 1);
        frame = Frame(0, Up(15, 10), Down(15, 10), Up(15, 10));
        ui.Update(ref frame, [Back, Front]);
        Check(ui.Consumed(0) && ui.ClickedButton(0) == 0 && ui.ClickedButton(2) == 2 && !ui.Clicked(1));

        // A lost host capture on one pointer leaves the other pointer armed.
        frame = Frame(3, Down(1, 1, 0), Down(15, 10));
        ui.Update(ref frame, [Back, Front]);
        frame = Frame(2);
        ui.Update(ref frame, [Back, Front]);
        Check(!ui.Held(1) && ui.Held(2));
        frame = Frame(0, Up(1, 1, 0), Up(15, 10));
        ui.Update(ref frame, [Back, Front]);
        Check(!ui.Consumed(0) && ui.ClickedButton(0) == 0 && ui.ClickedButton(1) == 2);
    }

    public static void Main()
    {
        Gesture();
        Cancellation();
        Limits();
        LayoutChanges();
        Overlays();
        OrderedInput();
        UiRect box = new(8, 4, 100, 10);
        Check(box.Inset(2).Fill(0.25f) == new UiRect(10, 6, 24, 6));
        Check(box.Fill(-1).Width == 0 && box.Fill(2) == box && box.Inset(100) == new UiRect(58, 9, 0, 0));
        Invalid(() => box.Fill(float.NaN));
        Invalid(() => box.Inset(-1));
        Invalid(() => new UiRect(0, 0, -1, 0).Fill(1));
        Console.WriteLine("UI checks passed");
    }
}
