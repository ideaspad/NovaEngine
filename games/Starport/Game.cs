using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Nova.Gameplay;
using Nova.Language;

namespace Desktop;

public static unsafe class Game
{
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint Enter(nint bind, NovaLangGame* output) =>
        GameHost.Bind(bind, output, static () => new Port());
}

// Reuse the portrait layout of the original Android game. Scale the sky to the
// surface, but keep square pixels on the rocket and labels on tall phones.
internal sealed class Port : Game2D
{
    private readonly UiContext ui = new();
    private readonly GameObject2D ship = new(4, 4);
    private readonly VfxPool exhaust = new(48);
    private VfxEmitter nozzleEmitter;
    private static readonly VfxStyle Flare = new(Texture: 6, StartColor: 0xffca78ff,
        EndColor: 0xff701900, Size: 28, EndSize: 9, Lifetime: .44f, Speed: 260,
        Gravity: 110, Angle: MathF.PI / 2, Spread: 1.65f, VelocityY: 80);
    private bool chinese, launched;
    private float height, time;

    public override void Update(ref GameFrame frame)
    {
        float w = frame.Width, h = frame.Height;
        float scale = MathF.Min(w / 1080, h / 1800);
        float x = w / 2, floor = .51f * h;
        UiRect left = new(w * .25f - 189 * scale, h * .85f - 76 * scale, 378 * scale, 152 * scale);
        UiRect right = left with { X = left.X + w / 2 };
        ui.Update(ref frame, [new UiButton(1, left), new UiButton(2, right)]);
        if (ui.Clicked(1)) chinese = !chinese;
        if (ui.Clicked(2)) launched = !launched;

        ulong elapsedNs = Math.Min(125_000_000UL, frame.ElapsedNs);
        float dt = elapsedNs * 1e-9f;
        time = (time + dt) % (MathF.Tau * 10);
        height = Math.Clamp(height + (launched ? dt : -dt) * 2.4f, 0, 1);
        float lift = height * height * (3 - 2 * height);
        float y = floor - h * .2f * lift + scale * 6 * MathF.Sin(time * 3);
        frame.Draw(1, 0, 0, w, h, texture: 1);
        frame.Draw(2, .19f * w - 144 * scale, .34f * h - 96 * scale,
                   288 * scale, 192 * scale, texture: 2, objectId: 2);
        frame.Draw(3, x - 300 * scale, .685f * h - 42 * scale,
                   600 * scale, 84 * scale, texture: 3, objectId: 3);

        float nozzle = y + 111 * scale;
        exhaust.Update(dt);
        if (launched) nozzleEmitter.Emit(exhaust, 0, 66, elapsedNs, 92, Flare);
        exhaust.Draw(ref frame, 100, 48, scale, x, nozzle);
        float flame = 25 + 83 * lift + 5 * MathF.Sin(32 * time);
        frame.Draw(5, x - 36 * scale, nozzle, 72 * scale, flame * scale, texture: 5);
        ship.X = x - 120 * scale;
        ship.Y = y - 144 * scale;
        ship.Width = 240 * scale;
        ship.Height = 288 * scale;
        ship.Draw(ref frame);

        float tw = (chinese ? 262 : 648) * scale;
        float th = (chinese ? 140 : 109) * scale;
        frame.Draw(7, x - tw / 2, h * .123f - th / 2, tw, th, texture: chinese ? 8u : 7u);
        frame.Draw(9, left.X, left.Y, left.Width, left.Height, texture: chinese ? 10u : 9u);
        uint label = (chinese ? 13u : 11u) + (launched ? 1u : 0u);
        frame.Draw(11, right.X, right.Y, right.Width, right.Height, texture: label);
    }
}
