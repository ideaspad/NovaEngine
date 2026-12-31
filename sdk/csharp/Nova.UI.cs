#nullable enable

using System;

namespace Nova.Gameplay;

/// <summary>Top-left layout coordinates. Right and bottom edges belong to the next control.</summary>
public readonly record struct UiRect(float X, float Y, float Width, float Height)
{
    internal void Validate()
    {
        if (!(Width >= 0 && Height >= 0 && float.IsFinite(X + Width) && float.IsFinite(Y + Height)))
            throw new ArgumentException("UI bounds must be finite with nonnegative dimensions.");
    }

    public bool Contains(float x, float y) =>
        x >= X && y >= Y && x < X + Width && y < Y + Height;

    /// <summary>Inset each axis separately, collapsing at the center if space runs out.</summary>
    public UiRect Inset(float pixels)
    {
        Validate();
        if (!float.IsFinite(pixels) || pixels < 0) throw new ArgumentOutOfRangeException(nameof(pixels));
        float dx = Math.Min(pixels, Width * 0.5f), dy = Math.Min(pixels, Height * 0.5f);
        return new(X + dx, Y + dy, Width - 2 * dx, Height - 2 * dy);
    }

    /// <summary>Left-aligned progress. Skip drawing the fill when its width is zero.</summary>
    public UiRect Fill(float fraction)
    {
        Validate();
        if (!float.IsFinite(fraction)) throw new ArgumentOutOfRangeException(nameof(fraction));
        return new(X, Y, Width * Math.Clamp(fraction, 0, 1), Height);
    }
}

/// <summary>Use a stable, nonzero ID. Disabled buttons block input without firing.</summary>
public readonly record struct UiButton(uint Id, UiRect Bounds, bool Enabled = true);

/// <summary>
/// Keep one per game. Submit the visible controls in paint order once per Update, before
/// routing unconsumed edges to gameplay. Only pointer edges are handled. The application
/// chooses the art and draws it using the same layout. No frame or control span is retained.
/// </summary>
public sealed class UiContext
{
    private readonly record struct Layout(uint Width, uint Height, float Scale, float OffsetX, float OffsetY);
    private readonly record struct Press(UiButton Owner, float X, float Y);

    // A cancelled pointer stays consumed until release, even after its owner disappears.
    // Pointer codes and frame edges each have their own 64-slot domain in GameFrame.
    private readonly Press[] presses = new Press[64];
    private readonly uint[] clicks = new uint[64];
    private Layout layout;
    private ulong captured, consumed;
    private int edgeCount;

    /// <summary>Clear all state, including the current frame's input receipts.</summary>
    public void Reset()
    {
        CancelCaptures();
        captured = consumed = 0;
        edgeCount = 0;
    }

    /// <summary>
    /// Disarm presses when the application replaces a modal or changes interaction mode
    /// without changing the visible IDs and geometry. Keep consuming their releases.
    /// </summary>
    public void CancelCaptures() => Array.Clear(presses);

    public bool Consumed(int edgeIndex)
    {
        if (edgeIndex < 0 || edgeIndex >= edgeCount) throw new ArgumentOutOfRangeException(nameof(edgeIndex));
        return (consumed & (1UL << edgeIndex)) != 0;
    }

    public bool Held(uint id)
    {
        if (id == 0) return false;
        foreach (Press press in presses)
            if (press.Owner.Id == id) return true;
        return false;
    }

    /// <summary>True for one or more clicks on this button in the current frame.</summary>
    public bool Clicked(uint id) => id != 0 && Array.IndexOf(clicks, id, 0, edgeCount) >= 0;

    /// <summary>Button ID on each successful release, otherwise zero. Iterate in GameFrame edge order.</summary>
    public uint ClickedButton(int edgeIndex)
    {
        if (edgeIndex < 0 || edgeIndex >= edgeCount) throw new ArgumentOutOfRangeException(nameof(edgeIndex));
        return clicks[edgeIndex];
    }

    private static UiButton Hit(ReadOnlySpan<UiButton> buttons, float x, float y)
    {
        for (int i = buttons.Length - 1; i >= 0; --i)
            if (buttons[i].Bounds.Contains(x, y)) return buttons[i];
        return default;
    }

    private void Revalidate(ReadOnlySpan<UiButton> buttons, Layout current)
    {
        if (layout != current)
        {
            CancelCaptures();
            layout = current;
            return;
        }
        for (int i = 0; i < presses.Length; ++i)
        {
            Press press = presses[i];
            if (press.Owner.Id != 0 && Hit(buttons, press.X, press.Y) != press.Owner)
                presses[i] = default;
        }
    }

    /// <summary>
    /// Screen pixels = layout * scale + offset. Capture on press and click only on release
    /// over the same topmost button. A missing or off-surface position never activates a button.
    /// A resize, mapping change, or loss of the original press target cancels that gesture.
    /// Animate the art independently if the hit rectangle should stay fixed.
    /// </summary>
    public void Update(ref GameFrame frame, scoped ReadOnlySpan<UiButton> buttons,
                       float scale = 1, float offsetX = 0, float offsetY = 0)
    {
        if (!float.IsFinite(scale) || scale <= 0) throw new ArgumentOutOfRangeException(nameof(scale));
        if (!float.IsFinite(offsetX)) throw new ArgumentOutOfRangeException(nameof(offsetX));
        if (!float.IsFinite(offsetY)) throw new ArgumentOutOfRangeException(nameof(offsetY));
        for (int i = 0; i < buttons.Length; ++i)
        {
            UiButton button = buttons[i];
            button.Bounds.Validate();
            if (button.Id == 0) throw new ArgumentException("Zero button ID.", nameof(buttons));
            for (int j = 0; j < i; ++j)
                if (buttons[j].Id == button.Id) throw new ArgumentException("Duplicate button ID.", nameof(buttons));
        }

        edgeCount = frame.EdgeCount;
        consumed = 0;
        Array.Clear(clicks, 0, edgeCount);
        Revalidate(buttons, new(frame.Width, frame.Height, scale, offsetX, offsetY));

        for (int i = 0; i < edgeCount; ++i)
        {
            Edge edge = frame.ReadEdge(i);
            if (edge.Kind != EdgeKind.Capture && edge.Kind != EdgeKind.Uncapture) continue;
            ulong pointer = 1UL << (int)edge.Code;
            float x = (edge.X - offsetX) / scale, y = (edge.Y - offsetY) / scale;
            UiButton hit = edge.HasPosition && edge.X >= 0 && edge.Y >= 0 &&
                           edge.X < layout.Width && edge.Y < layout.Height ? Hit(buttons, x, y) : default;
            if (edge.Kind == EdgeKind.Capture)
            {
                // A new down supersedes any missing up for the same host pointer.
                presses[edge.Code] = hit.Enabled ? new(hit, x, y) : default;
                if (hit.Id == 0)
                {
                    captured &= ~pointer;
                    continue;
                }
                captured |= pointer;
            }
            else
            {
                if ((captured & pointer) == 0) continue;
                if (hit.Enabled && hit == presses[edge.Code].Owner) clicks[i] = hit.Id;
                captured &= ~pointer;
                presses[edge.Code] = default;
            }
            consumed |= 1UL << i;
        }

        // The host can drop capture on focus loss without issuing a release edge.
        captured &= frame.Captured;
        for (int i = 0; i < presses.Length; ++i)
            if ((captured & (1UL << i)) == 0) presses[i] = default;
    }
}
