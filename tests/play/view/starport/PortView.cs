using System;
using System.Collections.Generic;
using System.Threading;
using Nova.Gameplay;
using Nova.Language;
using U = Nova.Ui;

namespace Desktop;

internal enum PortSkin { Default, Custom }
internal readonly record struct PortRoute(int Index, Edge Edge, U.UiPointer Result);

// The host creates one Port per playable view. Reopening creates a new instance.
// An acknowledgement publishes the UI view only. Never replay a gameplay click
// or a simulation step just because the resulting picture failed to present.
internal sealed partial class Port
{
    private static long nextInstance;
    private readonly U.UiViewport viewport = new();
    private readonly List<PortRoute> routes = new(2);
    private Buttons? staged, current;
    private U.UiDisplay? candidate;
    private ulong captured, generation, tick;
    private bool suspended, stopped, resuming, flightEnabled = true;
    private uint activated;
    private readonly record struct Layout(uint Width, uint Height, bool Chinese, bool Launched,
                                          bool Overlap, PortSkin Skin, bool Enabled, int State);
    private Layout shownLayout, drawnLayout;

    internal ulong InstanceId { get; } = checked((ulong)Interlocked.Increment(ref nextInstance));
    internal ulong WorldId { get; init; } = 1;
    internal ulong Target { get; init; } = 1;
    internal ulong TargetGeneration { get; private set; } = 1;
    internal bool Independent { get; init; }
    internal PortSkin Skin { get; set; }
    internal bool Overlap { get; set; }
    internal bool AlternateTitle { get; set; }
    internal bool WrongOrder { get; set; }
    internal bool FlightEnabled
    {
        get => flightEnabled;
        set
        {
            if (flightEnabled && !value) CancelCaptures();
            flightEnabled = value;
        }
    }
    internal bool Chinese => chinese;
    internal bool Launched => launched;
    internal float Height => height;
    internal float Time => time;
    internal uint Clicked { get; private set; }
    internal uint Holding => viewport.Held(1) ? 1u : viewport.Held(2) ? 2u : 0u;
    internal ulong Consumed { get; private set; }
    internal IReadOnlyList<PortRoute> Routes => routes;
    internal ulong InputVersion { get; private set; }
    internal ulong CandidateVersion => tick;
    internal ulong PresentedVersion { get; private set; }
    internal ulong PresentedSubmission { get; private set; }
    internal Button? Active { get; private set; }
    internal Button? Drawn { get; private set; }
    internal string? ActiveRevision => current?.Revision;
    internal U.UiDisplay? Shown => viewport.Shown;
    internal U.UiDisplay? Candidate => candidate;
    internal U.UiPointer HitTest(float x, float y) => viewport.HitTest(x, y);

    internal void Stage(Buttons next)
    {
        ArgumentNullException.ThrowIfNull(next);
        if (stopped || candidate != null) throw new InvalidOperationException("Finish the outstanding frame first");
        staged = next;
    }

    internal void CancelCaptures()
    {
        viewport.CancelCaptures();
        captured = 0;
    }

    private void ForgetDisplay()
    {
        viewport.Invalidate();
        captured = PresentedVersion = PresentedSubmission = 0;
        candidate = null;
        Active = null;
    }

    internal void Suspend()
    {
        if (stopped || suspended) return;
        suspended = true;
        viewport.Blur();
        ForgetDisplay();
    }

    internal void Resume()
    {
        if (stopped || !suspended) return;
        suspended = false;
        resuming = true;
        ++TargetGeneration;
    }

    internal void Stop()
    {
        if (stopped) return;
        Suspend();
        current = staged = null;
        stopped = true;
    }

    public override void Stop(Session session) => Stop();

    // Keep Game.cs's semantics of at most one toggle per button per frame.
    private bool Activated(uint action) => (activated & action) != 0;

    private void RouteInput(ref GameFrame frame)
    {
        if (suspended || stopped || candidate != null || (staged ?? current) == null)
            throw new InvalidOperationException("Expected a live view with bindings and no outstanding frame");
        if (Active != null && (shownLayout.Width != frame.Width || shownLayout.Height != frame.Height))
            ForgetDisplay();
        InputVersion = PresentedVersion;
        Clicked = activated = 0;
        Consumed = 0;
        routes.Clear();
        for (int i = 0; i < frame.EdgeCount; ++i)
        {
            Edge edge = frame.ReadEdge(i);
            if (edge.Kind is not (EdgeKind.Capture or EdgeKind.Uncapture)) continue;
            ulong bit = 1UL << (int)edge.Code;
            int x = edge.HasPosition ? edge.X : -1;
            int y = edge.HasPosition ? edge.Y : -1;
            bool press = edge.Kind == EdgeKind.Capture;
            var route = press ? viewport.Press(edge.Code, x, y) : viewport.Release(edge.Code, x, y);
            routes.Add(new(i, edge, route));
            if (route.Consumed) Consumed |= 1UL << i;
            if (press && route.Consumed && route.Status == U.UiStatus.Ok) captured |= bit;
            if (!press) captured &= ~bit;
            if (route.Activated && (route.Action != 2 || FlightEnabled))
            {
                Clicked = checked((uint)route.Action);
                activated |= Clicked;
            }
        }
        // A host can drop a capture without sending an up edge. A release
        // outside the target disarms only that pointer, preserving all others.
        ulong lost = captured & ~frame.Captured;
        if (lost == 0) return;
        for (uint id = 0; id < 64; ++id)
            if ((lost & (1UL << (int)id)) != 0) viewport.Release(id, -1, -1);
        captured &= frame.Captured;
    }

    private U.UiControl Control(bool left, float center, float y, float width, float scale,
                                uint image, ulong binding, U.FloatSlot? source)
    {
        // Control and parts share local coordinates. Parent clips horizontally,
        // child clips vertically. The extra paint in the custom skin must never
        // leak into adjacent controls or enlarge the input rect.
        float half = width * .5f;
        U.UiRect box = new(-half, -76, width, 152);
        U.UiTransform transform = new(scale, 0, center, 0, scale, y);
        U.UiRect parent = new(center - half * scale, 0, width * scale, drawnLayout.Height);
        U.UiRect child = new(0, y - 76 * scale, drawnLayout.Width, 152 * scale);
        var parts = new List<U.UiPart>(4);
        if (Skin == PortSkin.Custom || Overlap)
        {
            uint plate = left ? 0x352d77ffu : 0x168d96ffu;
            parts.Add(new(U.UiPaintSlot.Background, new(-half - 8, -84, width + 16, 168), 0, plate));
        }
        // The original PNG includes the label and the bevel. Never stretch a
        // cropped texture over its smaller destination in the GameFrame bridge.
        parts.Add(new(U.UiPaintSlot.Content, box, image,
                      !left && !FlightEnabled ? 0x909090ff : 0xffffffff));
        if (Skin == PortSkin.Custom)
        {
            uint accent = left ? 0xffcd72ff : 0xffefb4ff;
            parts.Add(new(U.UiPaintSlot.Effect, new(-half - 8, -84, width + 16, 14), 0, accent));
            parts.Add(new(U.UiPaintSlot.Foreground, new(-half - 8, 68, width + 16, 18), 0, 0x101531ff));
        }
        ulong action = left ? 1UL : 2UL;
        U.UiOwner owner = new(WorldId, InstanceId, action, binding, action, source);
        return new(owner, box, parts, U.UiInput.Receive, action, left || FlightEnabled,
                   transform, parent, child);
    }

    private void PaintButtons(ref GameFrame frame, float scale, uint label)
    {
        Buttons layout = (staged ?? current)!;
        Drawn = layout.Resolve(Independent, chinese && !launched && height == 0);
        drawnLayout = new(frame.Width, frame.Height, chinese, launched, Overlap, Skin, FlightEnabled, Drawn.State);
        bool rebind = !ReferenceEquals(layout, current) || drawnLayout != shownLayout || Active == null;
        // Failed presentations may have allocated a binding. They never
        // replace the visible binding or invalidate its in-progress presses.
        ulong binding = rebind ? checked(++generation) : viewport.Shown!.Frame.BindingGeneration;
        float left = frame.Width * .25f, y = frame.Height * .85f;
        float right = Overlap ? left + 210 * scale : frame.Width * .75f;
        var origin = new U.FloatSlot("c222000000000001", [Drawn.Placement], "9", "11",
                                    "width", "f222000000000001", "1");
        U.UiFrame state = new(InstanceId, ++tick, tick, binding, frame.Width, frame.Height, scale,
                              Language: chinese ? "zh-CN" : "en", Target: Target, TargetGeneration: TargetGeneration);
        candidate = viewport.Prepare(state, [
            Control(true, left, y, 378, scale, chinese ^ AlternateTitle ? 10u : 9u, binding, null),
            Control(false, right, y, Drawn.Width, scale, label, binding, origin)
        ]);
        // The negative control deliberately bypasses the snapshot order only
        // in this test renderer. Its pixels must disagree with the reported hit.
        for (int pass = 0; pass <= (WrongOrder ? 1 : 0); ++pass)
        {
            foreach (var draw in candidate.Commands)
            {
                uint texture = draw.Part.Texture;
                if ((WrongOrder && texture is 9 or 10) != (pass == 1)) continue;
                if (texture != 0 && (MathF.Abs(draw.UV.X) > 1e-5f || MathF.Abs(draw.UV.Y) > 1e-5f ||
                    MathF.Abs(draw.UV.Width - 1) > 1e-5f || MathF.Abs(draw.UV.Height - 1) > 1e-5f))
                    throw new InvalidOperationException("The sprite bridge requires an uncropped label");
                var r = draw.Pixels;
                uint tag = texture switch
                {
                    9 or 10 => 9,
                    11 or 12 or 13 or 14 => 11,
                    _ => 20u + (uint)(draw.Owner.LocalId - 1) * 4 + (uint)draw.Part.Slot
                };
                frame.Draw(tag, r.X, r.Y, r.Width, r.Height, draw.Part.Rgba, texture);
            }
        }
    }

    internal U.UiStatus Present(bool submitted, bool presented) =>
        Present(candidate, submitted ? tick : 0UL, presented);

    internal U.UiStatus Present(U.UiDisplay? ticket, ulong submission, bool presented)
    {
        if (candidate == null || !ReferenceEquals(ticket, candidate)) return U.UiStatus.Stale;
        var status = viewport.Present(candidate, submission, presented);
        if (status == U.UiStatus.Ok)
        {
            current = staged ?? current;
            shownLayout = drawnLayout;
            Active = Drawn;
            PresentedVersion = tick;
            PresentedSubmission = submission;
            resuming = false;
        }
        else if (Active != null && (shownLayout.Chinese != chinese || shownLayout.Launched != launched ||
                                   shownLayout.Enabled != FlightEnabled))
            ForgetDisplay(); // Already-dispatched gameplay made the old action unavailable.
        candidate = null;
        // A failed first display has no confirmed binding to fall back to.
        // Keep its data for retry without publishing any hit targets.
        if (current != null) staged = null;
        return status;
    }
}
