using Nova.Declarations;

namespace Demo;

[DeclaredType("d100000000000101", "Health", "Gameplay", Retired = new ulong[] { 3 })]
public sealed class Health
{
    [DeclaredField(1, "maxHp", "hp", "create", "prefab", "read", "update", "inspect",
        Minimum = "1", Default = "100")]
    public int MaxHp { get; set; }

    [DeclaredField(2, "recoverySpeed", "hp/s", "create", "prefab", "read", "update", "inspect",
        Minimum = "0", Default = "5")]
    public float RecoverySpeed;

    // Mutable gameplay state is deliberately absent from the asset contract.
    public int CurrentHp { get; set; }
}
