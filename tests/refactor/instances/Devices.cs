#nullable enable

using System;
using Nova.Declarations;
using Nova.Gameplay;

namespace RoomGame;

[DeclaredType("d400000000000001", "Door", "Gameplay")]
public sealed class Door : Behaviour
{
    [DeclaredField(1, "channel", "channel", "create", "prefab", "read", Minimum = "1")]
    public uint Channel { get; set; }

    [DeclaredField(2, "speed", "units/s", "create", "prefab", "read", Minimum = "0.001", Default = "1")]
    public float Speed { get; set; }

    // Per-instance state is deliberately absent from the asset declaration.
    public int Awakes { get; private set; }
    public int Toggles { get; private set; }
    public bool IsOpen { get; private set; }
    public float Progress { get; private set; }

    protected override void Awake()
    {
        if (++Awakes != 1 || Channel == 0 || !(Speed > 0) || !float.IsFinite(Speed))
            throw new InvalidOperationException("Door activated before configuration or activated twice");
    }

    internal void Toggle()
    {
        if (!IsAlive || !Enabled || !GameObject.ActiveInHierarchy || Awakes != 1)
            throw new InvalidOperationException("Inactive door");
        IsOpen = !IsOpen;
        ++Toggles;
    }

    protected override void Update(float dt)
    {
        Progress = Math.Clamp(Progress + (IsOpen ? Speed : -Speed) * dt, 0, 1);
    }
}

[DeclaredType("d400000000000002", "Switch", "Gameplay")]
public sealed class Switch : Behaviour
{
    [DeclaredField(1, "targetChannel", "channel", "create", "prefab", "read", Minimum = "1")]
    public uint TargetChannel { get; set; }

    public Door? Target { get; private set; }
    public int Awakes { get; private set; }

    public void Connect(Door door)
    {
        if (!IsAlive || !door.IsAlive || Target != null || Awakes != 0 || TargetChannel == 0 ||
            TargetChannel != door.Channel || GameObject.World != door.GameObject.World ||
            GameObject.Scene != door.GameObject.Scene)
            throw new InvalidOperationException("Invalid door binding");
        Target = door;
    }

    protected override void Awake()
    {
        if (++Awakes != 1 || Target == null || !Target.IsAlive || Target.GameObject.Scene != GameObject.Scene)
            throw new InvalidOperationException("Switch activated without a door in this scene");
    }

    public void Press()
    {
        if (!IsAlive || !Enabled || !GameObject.ActiveInHierarchy || Awakes != 1 || Target == null)
            throw new InvalidOperationException("Inactive switch");
        Target.Toggle();
    }
}
