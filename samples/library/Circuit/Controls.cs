using System;
using Nova.Gameplay;

namespace Desktop;

internal sealed class Controls
{
    private const uint White = 0xffffffff, Mint = 0x46e0b6ff, Gold = 0xffd56bff;
    private readonly UiContext ui = new();

    private enum Action : uint { Up = 1, Right, Down, Left, Undo, Reset, Continue }

    private static UiButton Button(Action action, float x, float y, float w, float h, bool enabled = true) =>
        new((uint)action, new UiRect(x - w / 2, y - h / 2, w, h), enabled);

    private static int Layout(Span<UiButton> buttons, Puzzle puzzle)
    {
        int count = 0;
        if (puzzle.Won)
            buttons[count++] = Button(Action.Continue, 780, 262, 220, 76);
        else
        {
            buttons[count++] = Button(Action.Up, 780, 186, 68, 68);
            buttons[count++] = Button(Action.Right, 856, 262, 68, 68);
            buttons[count++] = Button(Action.Down, 780, 338, 68, 68);
            buttons[count++] = Button(Action.Left, 704, 262, 68, 68);
        }
        buttons[count++] = Button(Action.Undo, 700, 433, 140, 58, puzzle.CanUndo);
        buttons[count++] = Button(Action.Reset, 860, 433, 140, 58);
        return count;
    }

    private static Action Key(uint code) => code switch
    {
        1 or 9 => Action.Left,    // Left or A
        2 or 11 => Action.Right,  // Right or D
        3 or 8 => Action.Up,      // Up or W
        4 or 10 => Action.Down,   // Down or S
        5 => Action.Undo,         // Z
        6 => Action.Reset,        // R
        7 => Action.Continue,     // Enter
        _ => 0
    };

    private ulong keys;
    public bool Consumed(int edge) => ui.Consumed(edge) || (keys & (1UL << edge)) != 0;

    public void Update(ref GameFrame frame, Viewport2D v, Puzzle puzzle)
    {
        Span<UiButton> buttons = stackalloc UiButton[6];
        int count = Layout(buttons, puzzle);
        ui.Update(ref frame, buttons[..count], v.Scale, v.OffsetX, v.OffsetY);

        // Merge clicks and key presses in input order. If the panel changes,
        // ignore later clicks on the old panel but keep handling new keys.
        keys = 0;
        bool oldPanel = false;
        for (int i = 0; i < frame.EdgeCount; ++i)
        {
            Edge edge = frame.ReadEdge(i);
            Action action;
            if (edge.Kind == EdgeKind.Press)
            {
                action = Key(edge.Code);
                if (action != 0) keys |= 1UL << i;
            }
            else if (!oldPanel) action = (Action)ui.ClickedButton(i);
            else continue;
            bool won = puzzle.Won;
            switch (action)
            {
                case Action.Up: puzzle.Move(0, -1); break;
                case Action.Right: puzzle.Move(1, 0); break;
                case Action.Down: puzzle.Move(0, 1); break;
                case Action.Left: puzzle.Move(-1, 0); break;
                case Action.Undo: puzzle.Undo(); break;
                case Action.Reset:
                    puzzle.Reset();
                    break;
                case Action.Continue when won:
                    if (puzzle.Complete) puzzle.Restart();
                    else puzzle.Next();
                    break;
            }
            if (puzzle.Won != won || action == Action.Reset)
            {
                ui.CancelCaptures();
                oldPanel = true;
            }
        }
    }

    public void Draw(ref GameFrame frame, Viewport2D v, Puzzle puzzle)
    {
        Affine2D canvas = v.ToScreen;
        canvas.Draw(ref frame, 3000, 780, 55, 280, 68, texture: 12);
        canvas.Draw(ref frame, 3008, 780, 500, 280, 36, texture: 13);
        for (int i = 0; i < Puzzle.LevelCount; ++i)
        {
            uint color = i + 1 < puzzle.Level || (i + 1 == puzzle.Level && puzzle.Won)
                ? Mint : i + 1 == puzzle.Level ? Gold : 0x314866ff;
            canvas.Draw(ref frame, 3010u + (uint)i, 690 + 90*i, 112, 76, 12, color);
        }
        Counter(ref frame, canvas, puzzle.Won ? 183 : 262, puzzle.Steps);

        Span<UiButton> buttons = stackalloc UiButton[6];
        int count = Layout(buttons, puzzle);
        foreach (UiButton button in buttons[..count])
        {
            Action action = (Action)button.Id;
            uint texture = action switch
            {
                Action.Undo => 8,
                Action.Reset => 9,
                Action.Continue => puzzle.Complete ? 11u : 10u,
                _ => 7
            };
            float angle = texture == 7 ? (button.Id - 1) * (MathF.PI / 2) : 0;
            UiRect r = button.Bounds;
            uint tint = !button.Enabled ? 0x7887aaff : ui.Held(button.Id) ? 0xc0d8eaff : White;
            float push = ui.Held(button.Id) ? 3 : 0;
            canvas.Draw(ref frame, 3000 + button.Id, r.X + r.Width / 2, r.Y + r.Height / 2 + push,
                        r.Width, r.Height, tint, texture, rotation: angle);
        }
    }

    // Bits run clockwise from the top, with the middle bar last.
    private static ReadOnlySpan<byte> Digits => [0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f];

    private static void Counter(ref GameFrame frame, Affine2D canvas, float y, int steps)
    {
        int value = Math.Min(steps, 999);
        for (int column = 0; column < 3; ++column)
        {
            int mask = Digits[value % 10];
            value /= 10;
            for (int bar = 0; bar < 7; ++bar)
            {
                if ((mask & (1 << bar)) == 0) continue;
                bool horizontal = bar is 0 or 3 or 6;
                int dx = horizontal ? 0 : bar is 1 or 2 ? 7 : -7;
                int dy = bar switch { 0 => -14, 1 or 5 => -7, 2 or 4 => 7, 3 => 14, _ => 0 };
                canvas.Draw(ref frame, 3020u + (uint)(column * 7 + bar), 780 + (1-column)*22 + dx, y + dy,
                            horizontal ? 13 : 4, horizontal ? 4 : 12, White);
            }
        }
        if (steps > 999)
        {
            canvas.Draw(ref frame, 3041, 815, y - 21, 10, 3, Gold);
            canvas.Draw(ref frame, 3042, 815, y - 21, 3, 10, Gold);
        }
    }
}
