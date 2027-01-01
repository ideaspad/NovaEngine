#nullable enable

using System;
using System.Collections.Generic;
using System.Linq;
using Nova.Application;
using Nova.Authoring;
using Nova.Gameplay;
using Starport;
using U = Nova.Ui;

namespace Project;

// The game owns button roles. Do not select the active placement by its row in JSON.
internal sealed record Button(int State, float Width)
{
#if !NOVA_PACK_ONLY
    public required string Placement { get; init; }
    public required string Layer { get; init; }
    public required string File { get; init; }
    public required string Path { get; init; }
    internal required U.FloatSlot Slot { get; init; }
    internal required object Source { get; init; }
#endif
}

internal sealed class Controls
{
    private readonly Dictionary<int, Button> entries = new();

#if !NOVA_PACK_ONLY
    public string Revision { get; }
#endif

    internal Controls(StartInfo info)
    {
        // Copy only validated values. A failed candidate must not unload the displayed layout.
        using var world = new World();
        var scene = ProjectScene.Load(world, info.Content, "starport:port", info.ContentPin, info.BuildId);
        world.Advance(0);
        world.EndFrame();
#if !NOVA_PACK_ONLY
        Revision = scene.Revision;
#endif
        foreach (var binding in scene.Bindings)
        {
            var field = binding.Source;
            var address = field.Source;
            var value = field.Current;
            var button = binding.Object.GetRequiredComponent<LaunchButton>();
            if (!button.IsAlive || binding.Object.Scene != world.Scenes.Main || binding.Object.Source != address ||
                field.IsMasked || value.TypeGuid != "f222000000000001" ||
                button.State is not (LaunchButton.Shared or LaunchButton.ChineseGround or LaunchButton.Independent))
                throw new InvalidOperationException("Unexpected or masked LaunchButton.");
            if (value.StableId == "2" && Equals(button.State, value.Runtime)) continue;
            if (value.StableId != "1" || !Equals(button.Width, value.Runtime))
                throw new InvalidOperationException("LaunchButton field does not match its declaration.");
            var entry = new Button(button.State, button.Width)
            {
#if !NOVA_PACK_ONLY
                Placement = address.Placements, Layer = value.Layer, File = value.File, Path = value.Path,
                Slot = new U.FloatSlot(address.RootGuid, address.Placements.Split('/'), address.LocalId,
                                       field.Component, "width", value.TypeGuid, value.StableId),
                Source = new
                {
                    address = new
                    {
                        address.RootGuid, placements = address.Placements.Split('/'), node = address.LocalId,
                        field.Component, value.TypeGuid, value.StableId, field = "width"
                    },
                    layers = field.Layers.Select((item, i) => new
                    {
                        item.Layer, item.Value, item.File, item.Path, sourceName = binding.SourceNames[i]
                    }).ToArray(),
                    runtime = button.Width, runtimeOverride = false, dynamic = false
                }
#endif
            };
            if (!entries.TryAdd(button.State, entry))
                throw new InvalidOperationException("Duplicate LaunchButton state.");
        }
        if (!entries.ContainsKey(LaunchButton.Shared) || !entries.ContainsKey(LaunchButton.Independent))
            throw new InvalidOperationException("Missing LaunchButton state.");
    }

    internal Button Resolve(bool chineseGround) =>
        chineseGround && entries.TryGetValue(LaunchButton.ChineseGround, out var local)
            ? local : entries[LaunchButton.Shared];
}

public sealed partial class Game
{
    private readonly U.UiViewport viewport = new();
    private Controls? controls, staged;
    private U.UiDisplay? pending;
    private ulong captured, tick, generation;
    private bool cancelled;
    private readonly record struct Layout(uint Width, uint Height, bool Chinese, bool Launched, int Role);
    private Layout shown, next;
    private Button drawn = null!;

    public void CancelInput()
    {
        viewport.CancelCaptures();
        captured = 0;
        cancelled = true;
    }

    private void Route(ref GameFrame frame)
    {
        if (shown.Width != frame.Width || shown.Height != frame.Height) CancelInput();
#if !NOVA_PACK_ONLY
        inputVersion = cancelled ? 0 : viewport.Shown?.Frame.Version ?? 0;
        clicked = 0;
        routes.Clear();
        decisions.Clear();
#endif
        if (cancelled) return;

        ulong handled = 0;
        for (int i = 0; i < frame.EdgeCount; ++i)
        {
            Edge edge = frame.ReadEdge(i);
            if (edge.Kind is not (EdgeKind.Capture or EdgeKind.Uncapture) || edge.Code >= 64) continue;
            int x = edge.HasPosition ? edge.X : -1;
            int y = edge.HasPosition ? edge.Y : -1;
            bool down = edge.Kind == EdgeKind.Capture;
            ulong bit = 1UL << (int)edge.Code;
            var hit = down ? viewport.Press(edge.Code, x, y) : viewport.Release(edge.Code, x, y);
            if (down && hit.Consumed && hit.Status == U.UiStatus.Ok) captured |= bit;
            if (!down) captured &= ~bit;
#if !NOVA_PACK_ONLY
            routes.Add(new
            {
                index = i, down, pointer = edge.Code, x, y, hit.Gesture, hit.Consumed,
                hit.Activated, hit.Action, status = hit.Status.ToString(),
                control = hit.Owner?.LocalId, generation = hit.Owner?.Generation
            });
#endif
            // As in the original game, dispatch at most one toggle per button in a frame.
            if (!hit.Activated || (handled & hit.Action) != 0) continue;
            handled |= hit.Action;
            Dispatch(hit.Action, hit.Gesture);
        }
        ulong lost = captured & ~frame.Captured;
        if (lost == 0) return;
        for (uint id = 0; id < 64; ++id)
            if ((lost & (1UL << (int)id)) != 0) viewport.Release(id, -1, -1);
        captured &= frame.Captured;
    }

    private U.UiControl Control(ulong action, float center, float y, float width, uint image)
    {
        var bounds = new U.UiRect(-width * .5f, -76, width, 152);
        var transform = new U.UiTransform(scale, 0, center, 0, scale, y);
        U.FloatSlot? source = null;
#if !NOVA_PACK_ONLY
        if (action == Flight) source = drawn.Slot;
#endif
        var owner = new U.UiOwner(instance, load, action, generation, action, source);
        // The normal skin keeps the original bevel. The held state darkens the
        // label and adds a narrow, non-interactive glint clipped to this control.
        U.UiPart[] parts = viewport.Held(action) && !cancelled && staged == null && shown == next
            ? [new(U.UiPaintSlot.Content, bounds, image, 0xcbd2ffff),
               new(U.UiPaintSlot.Effect, new(-width * .5f - 4, 10, width + 8, 4), 0, 0xffffff36)]
            : [new(U.UiPaintSlot.Content, bounds, image)];
        return new(owner, bounds, parts, U.UiInput.Receive, action, Transform: transform);
    }

    private void PaintButtons(ref GameFrame frame)
    {
        drawn = (staged ?? controls)!.Resolve(chinese && Grounded);
        next = new(frame.Width, frame.Height, chinese, launched, drawn.State);
        if (cancelled || staged != null || shown != next) generation = checked(generation + 1);
        ++tick;
        var state = new U.UiFrame(load, tick, tick, generation, frame.Width, frame.Height, scale,
                                  Language: chinese ? "zh-CN" : "en");
        float y = frame.Height * .85f;
        uint label = (chinese ? 13u : 11u) + (launched ? 1u : 0u);
        pending = viewport.Prepare(state, [
            Control(Language, frame.Width * .25f, y, 378, chinese ? 10u : 9u),
            Control(Flight, frame.Width * .75f, y, drawn.Width, label)
        ]);
        foreach (var command in pending.Commands)
        {
            uint tag = command.Owner.LocalId == Language ? 9u : 11u;
            if (command.Part.Slot == U.UiPaintSlot.Effect) tag += 20;
            var r = command.Pixels;
            frame.Draw(tag, r.X, r.Y, r.Width, r.Height, command.Part.Rgba, command.Part.Texture);
        }
    }

    public void Presented(ulong submission)
    {
        // Present consumes the prepared display even for an invalid receipt.
        // Leave it available for retry until a newer submission arrives.
        if (pending == null || submission <= (viewport.Shown?.Submission ?? 0) ||
            viewport.Present(pending, submission, true) != U.UiStatus.Ok)
            throw new InvalidOperationException("Starport requires one new display receipt per frame.");
        controls = staged ?? controls;
        staged = null;
        shown = next;
        pending = null;

        // Only a new receipt for this instance can confirm landing or the switch.
        if (groundSwitch == GroundSwitch.BeforeFlight && height > 0)
            groundSwitch = GroundSwitch.Airborne;
        else if (groundSwitch == GroundSwitch.Airborne && Grounded)
        {
            groundSwitch = GroundSwitch.Required;
            // A press begun during descent cannot supply a ground gesture.
            viewport.CancelCaptures();
            captured = 0;
        }
        else if (groundSwitch == GroundSwitch.AwaitingDisplay)
            groundSwitch = GroundSwitch.Complete;
        cancelled = false;
    }
}
