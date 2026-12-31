using Nova.Declarations;

namespace Demo;

// This unannotated counter belongs to the acceptance fixture, not the asset.
public static class SpriteAudit
{
    public static int Created;
}

[DeclaredType("d100000000000001", "Sprite", "Display")]
public sealed class Sprite
{
    public Sprite() => ++SpriteAudit.Created;

    [DeclaredField(2, "opacity", "ratio", "create", "prefab", "read", "update", "inspect",
        Minimum = "0", Maximum = "1", Default = "1")]
    public float Opacity;
}
