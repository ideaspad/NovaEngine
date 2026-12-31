#nullable enable
using System;
#if !RELAY_MODEL_ONLY
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Nova.Gameplay;
using Nova.Language;
#endif

namespace Desktop;

internal enum Mode { Relay, Gate }

// The original HostState coordinates and view IDs come from probes/new-game/relay.das
// and probes/combined/game.das. One Step receives all clicks on a distinct beat.
internal sealed class Round
{
    public Mode Mode { get; private set; }
    public int Tick { get; private set; }
    public int Actions { get; private set; }
    public int Events { get; private set; }
    public int Total { get; private set; }
    public int Score { get; private set; }
    public int X { get; private set; } = 360;
    public int Y => 640;
    public int View { get; private set; }
    public int Slot { get; private set; }
    public int Counter { get; private set; }
    public int Reserved => View + 16 * Slot + 65536 * Counter;
    public bool Won => View == (Mode == Mode.Relay ? 2 : 1);
    public bool Lost => View == (Mode == Mode.Relay ? 3 : 2);
    public int Deadline => Mode == Mode.Relay ? 48 : 120;

    public void Reset(Mode mode)
    {
        Mode = mode;
        Tick = Actions = Events = Total = Score = View = Slot = Counter = 0;
        X = 360;
    }

    public void Step(int tick, int clicks)
    {
        if (tick <= Tick) throw new ArgumentOutOfRangeException(nameof(tick));
        if (clicks < 0) throw new ArgumentOutOfRangeException(nameof(clicks));
        Tick = tick;
        Events = 0;
        Actions += clicks;
        if (Won || Lost) return;

        if (Mode == Mode.Gate)
        {
            // Gate accepts every click, including multiple actions on one beat.
            while (clicks-- > 0 && X < 424)
            {
                Score += 10;
                X += 16;
                ++Events;
            }
            View = X >= 424 ? 1 : Tick >= Deadline ? 2 : 0;
        }
        else
        {
            // A late click starts a fresh pair. The third following beat counts.
            if (Slot > 0 && Tick - Slot > 3) Slot = 0;
            if (clicks > 0)
            {
                Counter += clicks - 1;
                if (Slot == 0)
                    Slot = Tick;
                else
                {
                    Slot = 0;
                    Score += 25;
                    X -= 16;
                    Events = 1;
                }
            }
            // Process the final beat before deciding a timeout.
            View = Score >= 50 ? 2 : Tick >= Deadline ? 3 : Slot > 0 ? 1 : 0;
            if (Lost) Slot = 0;
        }
        Total += Events;
    }
}

#if !RELAY_MODEL_ONLY
public static unsafe class Game
{
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint Enter(nint bind, NovaLangGame* output) =>
        GameHost.Bind(bind, output, static () => new Arcade());
}

internal sealed class Arcade : Game2D
{
    // The probes supply explicit tick numbers. This playable host gives each
    // beat 200ms and collects all unconsumed down edges in the same interval.
    private const ulong BeatNs = 200_000_000;
    private const uint Mint = 0x5fe6d5ff, Amber = 0xffd26aff, Pink = 0xff739cff;
    private const uint White = 0xffffffff, Inactive = 0x304566ff;
    private static readonly UiButton RelayButton = new(1, new(224, 330, 240, 72));
    private static readonly UiButton GateButton = new(2, new(496, 330, 240, 72));
    private static readonly UiButton BackButton = new(3, new(780, 24, 160, 48));
    private static readonly UiButton MenuButton = new(4, new(360, 330, 240, 72));
    private readonly Round round = new();
    private readonly UiContext ui = new();
    private readonly VfxPool sparks = new(28);
    private readonly GameObject2D player = new(1, 1) { Tag = 200 };
    private ulong remainder;
    private int pending;
    private float scale, ox, oy, animation;
    private bool menu = true;

    private bool End => round.Won || round.Lost;
    private bool Relay => round.Mode == Mode.Relay;
    private uint Accent => Relay ? Mint : Amber;
    private float ProgressX => Relay ? 720 + (round.X - 360) * 15 : 240 + (round.X - 360) * 7.5f;

    private void Start(Mode mode)
    {
        round.Reset(mode);
        sparks.Reset();
        ui.Reset();
        remainder = 0;
        pending = 0;
        menu = false;
    }

    private void Beat()
    {
        round.Step(round.Tick + 1, pending);
        pending = 0;
        if (round.Events > 0)
            sparks.Burst(ProgressX, 260, round.Won ? 24 : 13, new VfxStyle(
                Texture: 5, StartColor: Accent, EndColor: Accent & 0xffffff00,
                Size: 26, EndSize: 3, Lifetime: 0.55f, Speed: 176, Gravity: 105));
        if (End) ui.Reset();
    }

    private void Advance(ulong elapsed, int clicks)
    {
        // Settle earlier beats without backdating an edge observed on this
        // frame. A tap on an exact boundary belongs to the closing beat.
        remainder += Math.Min(elapsed, BeatNs * 121);
        while (remainder > BeatNs && !End)
        {
            Beat();
            remainder -= BeatNs;
        }
        if (End) return;
        pending += clicks;
        if (remainder == BeatNs)
        {
            Beat();
            remainder = 0;
        }
    }

    public override void Update(ref GameFrame frame)
    {
        scale = MathF.Min(frame.Width / 960f, frame.Height / 540f);
        ox = (frame.Width - scale * 960) / 2;
        oy = (frame.Height - scale * 540) / 2;
        float dt = (float)(frame.ElapsedNs * 1e-9);
        animation = (animation + dt) % MathF.Tau;
        sparks.Update(dt);
        if (menu)
        {
            ui.Update(ref frame, [RelayButton, GateButton], scale, ox, oy);
            if (ui.Clicked(RelayButton.Id)) Start(Mode.Relay);
            else if (ui.Clicked(GateButton.Id)) Start(Mode.Gate);
        }
        else
        {
            UiButton back = End ? MenuButton : BackButton;
            ui.Update(ref frame, [back], scale, ox, oy);
            if (ui.Clicked(back.Id))
            {
                menu = true;
                ui.Reset();
            }
            else if (!End)
            {
                int clicks = 0;
                for (int i = 0; i < frame.EdgeCount; ++i)
                {
                    if (ui.Consumed(i)) continue;
                    Edge edge = frame.ReadEdge(i);
                    if ((edge.Kind == EdgeKind.Capture && edge.HasPosition) ||
                        (edge.Kind == EdgeKind.Press && edge.Code == 0))
                        ++clicks;
                }
                Advance(frame.ElapsedNs, clicks);
            }
        }

        frame.Draw(1, 0, 0, frame.Width, frame.Height, texture: 6);
        if (!menu) Instruments(ref frame);
        if (menu || End)
        {
            Paint(ref frame, 2, new(192, 78, 576, 224), White, menu ? 7u : round.Won ? 9u : 10u);
            if (menu)
            {
                Button(ref frame, RelayButton, 8);
                Button(ref frame, GateButton, 13);
            }
            else Button(ref frame, MenuButton, 11);
        }
        else
        {
            Button(ref frame, BackButton, 11);
            Track(ref frame);
        }
        if (!menu) sparks.Draw(ref frame, 300, 28, scale, ox, oy);
    }

    private void Button(ref GameFrame frame, UiButton button, uint texture)
    {
        UiRect box = button.Bounds;
        uint tag = 10 + button.Id * 2;
        Paint(ref frame, tag, box with { Y = box.Y + 6 }, 0x020722b0, texture);
        if (ui.Held(button.Id)) box = box with { Y = box.Y + 3 };
        Paint(ref frame, tag + 1, box, White, texture);
    }

    private void Paint(ref GameFrame frame, uint tag, UiRect box, uint tint = White, uint texture = 0)
    {
        frame.Draw(tag, ox + box.X * scale, oy + box.Y * scale,
                   box.Width * scale, box.Height * scale, tint, texture);
    }

    private void Instruments(ref GameFrame frame)
    {
        Paint(ref frame, 100, new(36, 20, 210, 56), 0x041630e6);
        Paint(ref frame, 101, new(54, 34, 28, 28), round.Won ? 0x87fa98ff : round.Lost ? 0xff526dff : Accent);
        for (int i = 0; i < (Relay ? 2 : 4); ++i)
        {
            uint color = i < round.Total ? Accent : i == round.Total && round.Slot != 0 ? Pink : Inactive;
            Paint(ref frame, 102 + (uint)i, new(106 + 32 * i, 38, 20, 20), color);
        }
        Digit(ref frame, 110, 440, round.Score / 10);
        Digit(ref frame, 120, 486, round.Score % 10);
    }

    private void Digit(ref GameFrame frame, uint tag, float x, int digit)
    {
        // Clockwise from the top, then the center segment.
        ReadOnlySpan<byte> masks = [63, 6, 91, 79, 102, 109, 125, 7, 127, 111];
        ReadOnlySpan<UiRect> cells = [
            new(x + 4, 20, 26, 6), new(x + 28, 25, 6, 21), new(x + 28, 50, 6, 21),
            new(x + 4, 70, 26, 6), new(x, 50, 6, 21), new(x, 25, 6, 21), new(x + 4, 45, 26, 6)
        ];
        for (int i = 0; i < cells.Length; ++i)
            if ((masks[digit] & (1 << i)) != 0)
                Paint(ref frame, tag + (uint)i, cells[i]);
    }

    private void Track(ref GameFrame frame)
    {
        Paint(ref frame, 210, new(170, 198, 620, 124), 0x041630b0);
        Paint(ref frame, 211, new(240, 258, 480, 4), Inactive);
        int stations = Relay ? 2 : 4;
        for (int i = 0; i <= stations; ++i)
        {
            float x = Relay ? 720 - i * 240 : 240 + i * 120;
            uint color = i <= round.Total ? Accent : 0x8298b9ff;
            Paint(ref frame, 220 + (uint)i, new(x - 19, 241, 38, 38), color, 2);
        }
        float pulse = MathF.Sin(animation * 9);
        float size = round.Slot == 0 ? 95 : 136 + 12 * pulse;
        Paint(ref frame, 212, new(ProgressX - size / 2, 260 - size / 2, size, size),
              round.Slot == 0 ? Accent : Pink, 5);
        player.X = ox + (ProgressX - 35) * scale;
        player.Y = oy + (225 + pulse * 2) * scale;
        player.Width = player.Height = 70 * scale;
        player.Draw(ref frame);

        float beat = remainder / (float)BeatNs;
        float left = 1 - (round.Tick + beat) / round.Deadline;
        UiRect timer = new(170, 472, 620, 9);
        Paint(ref frame, 230, timer, Inactive);
        if (left > 0) Paint(ref frame, 231, timer.Fill(left), left < 0.2f ? Pink : Accent);
        if (round.Slot != 0)
        {
            // Every lit segment is a remaining opportunity to close the pair.
            for (int i = 0; i < 3; ++i)
                Paint(ref frame, 232 + (uint)i, new(400 + i * 56, 352, 48, 10),
                      i < 3 - (round.Tick - round.Slot) ? Pink : Inactive);
        }
    }
}
#endif
