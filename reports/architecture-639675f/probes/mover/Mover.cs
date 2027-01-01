using System.Numerics;
using Nova.Declarations;
using Nova.Gameplay;

namespace Meadow;

[DeclaredType("d639000000000001", "Mover", "Meadow")]
public sealed class Mover : Behaviour
{
    [DeclaredField(1, "speed", "units/s", "create", "prefab", "read",
        Minimum = "0", Maximum = "20", Default = "1.5")]
    public float Speed { get; set; }

    protected override void Update(float dt)
        => Transform.LocalPosition += Vector2.UnitX * (Speed * dt);
}
