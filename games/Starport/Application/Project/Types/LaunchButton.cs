using Nova.Declarations;
using Nova.Gameplay;

namespace Starport;

[DeclaredType("f222000000000001", "LaunchButton", "Starport")]
public sealed class LaunchButton : Behaviour
{
    // At x = 810 in the 1080 px design, a width of 540 reaches the right edge.
    [DeclaredField(1, "width", "px", "create", "prefab", "read", "update",
        Minimum = "1", Maximum = "540", Default = "378")]
    public float Width { get; set; }

    // Resolve the active control by state even after placements are reordered.
    public const int Shared = 0;
    public const int ChineseGround = 1;
    public const int Independent = 2;

    [DeclaredField(2, "state", "state", "create", "prefab", "read", "update",
        Minimum = "0", Maximum = "2", Default = "0")]
    public int State { get; set; }
}
