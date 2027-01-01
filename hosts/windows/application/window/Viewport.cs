#nullable enable
using System;

namespace Nova.Application;

// The GPU always owns the entire canvas. Each displayed pixel and its
// corresponding input edge select the same texel of an integer-sized cell.
internal sealed class Viewport
{
    internal int Width { get; }
    internal int Height { get; }
    internal int Divisor { get; }
    internal int PhaseX { get; }
    internal int PhaseY { get; }
    internal int ClientWidth => Width / Divisor;
    internal int ClientHeight => Height / Divisor;
    internal int CanvasBytes { get; }
    internal int ClientBytes => ClientWidth * ClientHeight * 4;

    internal Viewport(int width, int height, int availableWidth, int availableHeight,
                      int divisor = 0, int phaseX = 0, int phaseY = 0)
    {
        if (width is <= 0 or > short.MaxValue || height is <= 0 or > short.MaxValue ||
            (long)width * height > Array.MaxLength / 4)
            throw new ArgumentException($"Invalid canvas {width}x{height}.");
        if (availableWidth <= 0 || availableHeight <= 0 || divisor < 0)
            throw new ArgumentException("Expected a positive work area and nonnegative divisor.");
        if (divisor == 0)
        {
            divisor = Math.Max((width - 1) / availableWidth, (height - 1) / availableHeight) + 1;
            while (divisor <= Math.Min(width, height) && (width % divisor != 0 || height % divisor != 0))
                ++divisor;
        }
        if (width % divisor != 0 || height % divisor != 0 ||
            width / divisor > availableWidth || height / divisor > availableHeight)
            throw new ArgumentException($"No exact {width}x{height} / {divisor} client fits {availableWidth}x{availableHeight}.");
        if (phaseX < 0 || phaseX >= divisor || phaseY < 0 || phaseY >= divisor)
            throw new ArgumentException("Sampling phase must be inside one display cell.");
        Width = width;
        Height = height;
        CanvasBytes = width * height * 4;
        Divisor = divisor;
        PhaseX = phaseX;
        PhaseY = phaseY;
    }

    // A captured release may be outside the client. Never clamp it to a button.
    internal int CanvasX(int x) => checked(x * Divisor + PhaseX);
    internal int CanvasY(int y) => checked(y * Divisor + PhaseY);

    internal void Project(ReadOnlySpan<byte> rgba, Span<byte> bgra)
    {
        if (rgba.Length != CanvasBytes || bgra.Length != ClientBytes || rgba.Overlaps(bgra))
            throw new ArgumentException("Expected distinct, tightly packed canvas and client pixels.");
        int target = 0;
        for (int y = 0; y < ClientHeight; ++y)
        {
            int source = (CanvasY(y) * Width + CanvasX(0)) * 4;
            for (int x = 0; x < ClientWidth; ++x, source += Divisor * 4)
            {
                bgra[target++] = rgba[source + 2];
                bgra[target++] = rgba[source + 1];
                bgra[target++] = rgba[source];
                bgra[target++] = 255;
            }
        }
    }
}
