using System.Numerics;
using Nova.Declarations;
using Nova.Gameplay;

namespace Starfall;

[DeclaredType("f211000000000001", "Thruster", "Starfall")]
public sealed class Thruster : Behaviour
{
    [DeclaredField(1, "speed", "px/s", "create", "prefab", "read", "update",
        Minimum = "0", Default = "15", Aliases = new[] { "velocity" })]
    public float Speed { get; set; }

    protected override void Update(float dt)
        => Transform.LocalPosition += Vector2.UnitX * (Speed * dt);
}
