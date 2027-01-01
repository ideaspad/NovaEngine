#nullable enable
using System;
using Nova.Gameplay;

namespace Nova.Application;

/// <summary>One installation and one local user directory. Source assets are mutable only in preview.</summary>
public sealed record StartInfo(string Content, string? ContentPin, string? BuildId, string SaveRoot)
{
    /// <summary>
    /// During Update, the effective nanoseconds since the previous frame was shown.
    /// Use once for feedback that first appeared in that frame. Explicitly stepped
    /// hosts can omit this clock: GameFrame.ElapsedNs already starts at presentation.
    /// </summary>
    public Func<ulong>? SincePresentationNs { get; init; }
}

/// <summary>A loaded module owns the game until process exit. A frame is borrowed during Update only.</summary>
public interface IApplication : IDisposable
{
    void Start(StartInfo info);
    void Update(ref GameFrame frame);
    void Presented(ulong submission);
    void CancelInput();
#if !NOVA_PACK_ONLY
    // Validate the complete candidate before invoking the image publisher.
    // Publish game bindings only if that callback returns successfully.
    void Reload(Action? beforePublish = null);
    Observation Inspect();
#endif
}

#if !NOVA_PACK_ONLY
/// <summary>Top-left logical coordinates in paint order. Id is stable within one Load and Generation.</summary>
public sealed record Target(string Id, string Action, float X, float Y, float Width, float Height,
                            ulong Generation = 1, object? Source = null);

/// <summary>One game-owned decision caused by the current input. Request is the real business receipt.</summary>
public sealed record Decision(string Target, string Action, bool Accepted, string Reason,
                              string Request, string Measure, long Before, long After, bool Feedback);

/// <summary>Inspect after Presented. State describes the drawn frame and may contain project-specific data.</summary>
public sealed record Observation(ulong World, ulong Load, object State, Target[] Targets, Decision? Decision = null);
#endif
