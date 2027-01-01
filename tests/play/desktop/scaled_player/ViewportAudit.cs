using System;
using System.Text.Json;
using Nova.Application;

internal static class ViewportAudit
{
    private static void Check(bool test, string name)
    {
        if (!test) throw new InvalidOperationException(name);
    }

    // Interpolate the UV sent to quad.hlsl at each client pixel centre in single precision.
    private static int Source(int value, int size, int divisor)
    {
        float u = (value + .5f) / (size / divisor);
        float left = (1f - divisor) * .5f;
        float right = left + size;
        float coordinate = (1f - u) * left + u * right;
        return (int)Math.Clamp(MathF.Floor(coordinate), 0f, size - 1f);
    }

    private static void Main()
    {
        int grids = 0, controls = 0;
        long pixels = 0;
        var sizes = new[] { (1080, 1800), (960, 720), (960, 540), (1920, 1080), (328, 456), (3, 3), (1, 1) };
        foreach (var (width, height) in sizes)
        {
            byte[] canvas = new byte[width * height * 4];
            new Random(81227).NextBytes(canvas);
            for (int divisor = 1; divisor <= Math.Min(width, height); ++divisor)
            {
                if (width % divisor != 0 || height % divisor != 0) continue;
                var view = new Viewport(width, height, width / divisor, height / divisor);
                Check(view.Divisor == divisor && view.PhaseX == 0 && view.PhaseY == 0, "default phase");
                byte[] bgra = new byte[view.ClientBytes];
                view.Project(canvas, bgra);
                int target = 0;
                for (int y = 0; y < view.ClientHeight; ++y)
                {
                    int py = Source(y, height, divisor);
                    Check(py == view.CanvasY(y), "vertical input mapping");
                    for (int x = 0; x < view.ClientWidth; ++x)
                    {
                        int px = Source(x, width, divisor);
                        Check(px == view.CanvasX(x), "horizontal input mapping");
                        int source = (py * width + px) * 4;
                        Check(bgra[target] == canvas[source + 2] && bgra[target + 1] == canvas[source + 1] &&
                              bgra[target + 2] == canvas[source] && bgra[target + 3] == 255, "projected RGB");
                        target += 4;
                        ++pixels;
                    }
                }
                ++grids;
                if (divisor > 1)
                {
                    Check((int)MathF.Floor(.5f * divisor) != view.CanvasX(0), "phase-sensitive control");
                    Check(view.CanvasX(-1) < 0 && view.CanvasY(-1) < 0, "release outside client");
                    ++controls;
                }
            }
        }
        Console.WriteLine(JsonSerializer.Serialize(new { ok = true, grids, pixels, controls, gpu = false }));
    }
}
