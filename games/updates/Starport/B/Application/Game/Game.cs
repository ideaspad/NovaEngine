#nullable enable

using System;
using System.Threading;
using Nova.Application;
using Nova.Gameplay;

namespace Project;

/// <summary>One Starport flight session. Only the host owns the window and display acknowledgements.</summary>
public sealed partial class Game : IApplication
{
    private const ulong Language = 1, Flight = 2;
    private static long nextInstance;
    private readonly ulong instance = checked((ulong)Interlocked.Increment(ref nextInstance));
    private const ulong load = 1;
    private readonly GameObject2D ship = new(4, 4);
    private readonly VfxPool exhaust = new(48);
    private VfxEmitter emitter;
    private static readonly VfxStyle Flare = new(Texture: 6, StartColor: 0xffca78ff,
        EndColor: 0xff701900, Size: 28, EndSize: 9, Lifetime: .44f, Speed: 260,
        Gravity: 110, Angle: MathF.PI / 2, Spread: 1.65f, VelocityY: 80);

    private enum GroundSwitch { BeforeFlight, Airborne, Required, AwaitingDisplay, Complete }
    private GroundSwitch groundSwitch;
    private bool chinese, launched, stopped;
    private float height, time, scale, rocketX, rocketY, nozzle;
    private bool Grounded => !launched && height == 0;

    public void Start(StartInfo info)
    {
        ObjectDisposedException.ThrowIf(stopped, this);
        if (controls != null || staged != null) throw new InvalidOperationException("Already started.");
        staged = new Controls(info);
#if !NOVA_PACK_ONLY
        start = info;
#endif
    }

    private void Dispatch(ulong action, ulong gesture)
    {
        bool left = action == Language;
        // A completed release may refer to the old layout while a new one is
        // ready for display. Never transfer that action to the new binding.
        bool blocked = staged == null && !left && !launched &&
            groundSwitch is GroundSwitch.Required or GroundSwitch.AwaitingDisplay;
        bool accepted = staged == null && !blocked;
#if !NOVA_PACK_ONLY
        bool before = left ? chinese : launched;
#endif
        if (accepted)
        {
            if (left)
            {
                chinese = !chinese;
                if (groundSwitch == GroundSwitch.Required)
                    groundSwitch = GroundSwitch.AwaitingDisplay;
            }
            else launched = !launched;
            notice = 0;
        }
        // A switch accepted earlier in this frame needs display, not another tap.
        else if (groundSwitch != GroundSwitch.AwaitingDisplay)
        {
            retryControl = blocked ? Language : action;
            notice = 1.2f;
        }
#if !NOVA_PACK_ONLY
        string name = left ? "language" : "flight";
        string request = accepted ? $"{session}/{gesture}" : string.Empty;
        if (accepted)
        {
            if (left) lastLanguageRequest = request;
            else lastFlightRequest = request;
        }
        clicked = action;
        string reason = accepted ? "accepted" : blocked ? "ground_switch_required" : "binding_changed";
        decisions.Add(new Decision(name, name, accepted, reason,
            request, left ? "chinese" : "launched", before ? 1 : 0, (left ? chinese : launched) ? 1 : 0,
            accepted || notice > 0));
#endif
    }

    public void Update(ref GameFrame frame)
    {
        ObjectDisposedException.ThrowIf(stopped, this);
        if (pending != null || (controls ?? staged) == null)
            throw new InvalidOperationException("Start and present the previous Starport frame first.");

        Route(ref frame);
        ulong elapsed = Math.Min(125_000_000UL, frame.ElapsedNs);
        float dt = elapsed * 1e-9f;
        time = (time + dt) % (MathF.Tau * 10);
#if !NOVA_PACK_ONLY
        float previousHeight = height;
#endif
        height = Math.Clamp(height + (launched ? dt : -dt) * 2.4f, 0, 1);
        float lift = height * height * (3 - 2 * height);
        float w = frame.Width, h = frame.Height;
        scale = MathF.Min(w / 1080, h / 1800);
        rocketX = w / 2;
        rocketY = .51f * h - h * .2f * lift + scale * 6 * MathF.Sin(time * 3);
        nozzle = rocketY + 111 * scale;
#if !NOVA_PACK_ONLY
        if (previousHeight > 0 && Grounded)
        {
            ++landings;
            lastLanding = tick + 1;
        }
#endif

        frame.Draw(1, 0, 0, w, h, texture: 1);
        frame.Draw(2, .19f * w - 144 * scale, .34f * h - 96 * scale,
                   288 * scale, 192 * scale, texture: 2, objectId: 2);
        frame.Draw(3, rocketX - 300 * scale, .685f * h - 42 * scale,
                   600 * scale, 84 * scale, texture: 3, objectId: 3);
        StepPlume(elapsed);
        exhaust.Draw(ref frame, 100, exhaust.Capacity, scale, rocketX, nozzle);
        float flame = 25 + 83 * lift + 5 * MathF.Sin(32 * time);
        frame.Draw(5, rocketX - 36 * scale, nozzle, 72 * scale, flame * scale, texture: 5);
        ship.X = rocketX - 120 * scale;
        ship.Y = rocketY - 144 * scale;
        ship.Width = 240 * scale;
        ship.Height = 288 * scale;
        ship.Draw(ref frame);

        float tw = (chinese ? 262 : 648) * scale;
        float th = (chinese ? 140 : 109) * scale;
        frame.Draw(7, rocketX - tw / 2, h * .123f - th / 2, tw, th, texture: chinese ? 8u : 7u);
        PaintButtons(ref frame);
        if (notice > 0)
        {
            Prompt.Draw(ref frame, scale, chinese, retryControl == Language);
            notice = MathF.Max(0, notice - dt);
        }
    }

    private void StepPlume(ulong elapsed)
    {
        if (elapsed == 0) return;
        exhaust.Update(elapsed * 1e-9f);
#if !NOVA_PACK_ONLY
        ++steps;
        elapsedNs += elapsed;
#endif
        if (!launched) return;
        var births = emitter.Emit(exhaust, 0, 66, elapsed, 92, Flare);
#if !NOVA_PACK_ONLY
        emitted += (ulong)births.Emitted;
        dropped += births.Dropped;
#endif
    }

    public void Dispose()
    {
        if (stopped) return;
        stopped = true;
        viewport.Invalidate();
        pending = null;
        controls = staged = null;
        exhaust.Reset();
    }

    private ulong retryControl;
    private float notice;
}
