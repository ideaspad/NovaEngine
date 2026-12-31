using System;
using System.Runtime.CompilerServices;
using Nova.Gameplay;

static class Program
{
    private static void Check(bool ok, [CallerLineNumber] int line = 0)
    {
        if (!ok) throw new Exception($"Spatial check failed on line {line}");
    }

    private static void Reject<T>(Action operation, [CallerLineNumber] int line = 0) where T : Exception
    {
        try { operation(); }
        catch (T) { return; }
        throw new Exception($"Expected {typeof(T).Name} on line {line}");
    }

    // Sprite commands store floats. Fractional scales cannot round-trip bit for bit.
    private static bool Near(float a, float b) => Math.Abs(a - b) < 0.001f;

    private static void Viewports()
    {
        var wide = new Viewport2D(2520, 1080, 960, 540);
        Check(wide.Scale == 2 && wide.OffsetX == 300 && wide.OffsetY == 0);
        Check(wide.TryUnproject(300, 0, out float x, out float y) && x == 0 && y == 0);
        Check(!wide.TryUnproject(299, 400, out x, out y) && x == 0 && y == 0);
        Check(!wide.TryUnproject(2220, 0, out _, out _));
        Check(!wide.TryUnproject(301, 1080, out _, out _));
        Check(!wide.TryUnproject(float.NaN, 1, out _, out _));

        var tall = new Viewport2D(480, 800, 960, 540);
        Check(tall.Scale == 0.5f && tall.OffsetX == 0 && tall.OffsetY == 265);
        Check(!tall.TryUnproject(10, 264, out _, out _));
        Check(tall.TryUnproject(240, 400, out x, out y) && x == 480 && y == 270);
        Check(!tall.TryUnproject(200, 535, out _, out _));

        var view = new Viewport2D(1280, 720, 960, 540);
        var centered = view.Camera(480, 270);
        Check(centered.X == 0 && centered.Y == 0);
        var child = centered * Affine2D.Local(20, 80);
        Check(child.TryInverse(40, 200, out x, out y) && Near(x, 10) && Near(y, 70));

        for (uint width = 321; width < 2300; width++)
        {
            var resized = new Viewport2D(width, 720, 960, 540);
            Check(!resized.TryUnproject(resized.Px(960), resized.Py(270), out _, out _));
            Check(!resized.TryUnproject(resized.Px(480), resized.Py(540), out _, out _));
            Check(resized.TryUnproject(resized.Px(400), resized.Py(300), out x, out y)
                  && Near(x, 400) && Near(y, 300));
        }
    }

    private static void Mapping()
    {
        var view = new Viewport2D(2520, 1080, 960, 540);
        var camera = view.Camera(12, -40, 2, MathF.PI / 2);
        camera.Map(12, -40, out float x, out float y);
        Check(Near(x, 1260) && Near(y, 540));
        camera.Map(32, -40, out x, out y);
        Check(Near(x, 1260) && Near(y, 460));

        var parent = Affine2D.Local(80, 90, MathF.PI / 2, 2, -3);
        var child = Affine2D.Local(10, 5, scaleX: 0.5f);
        (parent * child).Map(4, 1, out x, out y);
        Check(Near(x, 98) && Near(y, 114));
        var quad = (camera * parent * child).Sprite(4, 1, 20, 36, 0.2f, 0, 1);
        quad.Map(0, 1, out float px, out float py);
        camera.Map(x, y, out float cx, out float cy);
        Check(Near(px, cx) && Near(py, cy));
        Check(quad.TryInverse(px, py, out x, out y) && Near(x, 0) && Near(y, 1));

        // Shear, mirror, rotate, zoom and translate across both camera axes.
        var shear = new Affine2D(1, 0.25f, -12, -0.75f, 1, 38);
        for (int i = 0; i < 720; ++i)
        {
            var pose = camera * shear * Affine2D.Local(i % 32, -27, i * 0.02f, 2, -0.5f);
            pose.Map(-9, 43, out px, out py);
            Check(pose.TryInverse(px, py, out x, out y) && Near(x, -9) && Near(y, 43));
        }
        foreach (float scale in new[] { 1e-30f, 1e30f })
        {
            var m = Affine2D.Local(0, 0, scaleX: scale, scaleY: scale);
            Check(m.TryInverse(scale, scale, out x, out y) && Near(x, 1) && Near(y, 1));
        }
    }

    private static void Submission()
    {
        uint[] words = new uint[GameFrame.HeaderWords + GameFrame.MaxSprites * GameFrame.SpriteWords];
        GameFrame frame = new(default, 0, 0, new uint[265], words);
        var view = new Viewport2D(2520, 1080, 960, 540);
        var screen = view.ToScreen;
        screen.Draw(ref frame, 93, 80, 60, 20, 10, 0x12345678, 5, 7);
        Check(frame.SpriteCount == 1);
        var row = words.AsSpan(GameFrame.HeaderWords, GameFrame.SpriteWords);
        Check(row[6] == 0x12345678 && row[7] == 93 && row[8] == 5 && row[9] == 7);
        float[] expected = { 40, 0, 440, 0, 20, 110 };
        for (int i = 0; i < expected.Length; ++i)
            Check(BitConverter.UInt32BitsToSingle(row[i]) == expected[i]);

        // A failed projection cannot consume a slot or reserve the object ID.
        var saved = words.AsSpan().ToArray();
        try
        {
            Affine2D.Identity.Draw(ref frame, 10, float.MaxValue, 1, float.MaxValue, 3,
                                   objectId: 8, anchorX: 0);
            Check(false);
        }
        catch (OverflowException) { }
        try { default(Affine2D).Draw(ref frame, 11, 2, 2, 8, 8, objectId: 8); Check(false); }
        catch (InvalidOperationException) { }
        try { screen.Draw(ref frame, 12, 0, 0, 1, 1, objectId: 7); Check(false); }
        catch (InvalidOperationException) { }
        Check(saved.AsSpan().SequenceEqual(words));
        screen.Draw(ref frame, 13, 10, 20, 20, 10, objectId: 8,
                    rotation: MathF.PI / 2, anchorX: 0, anchorY: 1);
        Check(frame.SpriteCount == 2);
        row = words.AsSpan(GameFrame.HeaderWords + GameFrame.SpriteWords, GameFrame.SpriteWords);
        float[] rotated = { 0, -20, 340, 40, 0, 40 };
        for (int i = 0; i < rotated.Length; ++i)
            Check(Near(BitConverter.UInt32BitsToSingle(row[i]), rotated[i]));
    }

    private static void Invalid()
    {
        var view = new Viewport2D(640, 480, 640, 480);
        Reject<ArgumentException>(() => new Viewport2D(0, 1, 20, 30));
        Reject<ArgumentException>(() => new Viewport2D(1, 1, float.Epsilon, float.Epsilon));
        Reject<InvalidOperationException>(() => default(Viewport2D).Px(1));
        Check(!default(Viewport2D).TryUnproject(0, 0, out _, out _));
        foreach (float bad in new[] { 0, -1, float.NaN, float.PositiveInfinity })
        {
            Reject<ArgumentException>(() => new Viewport2D(640, 480, bad, 480));
            Reject<ArgumentException>(() => view.Camera(0, 0, zoom: bad));
            Reject<ArgumentException>(() => view.ToScreen.Sprite(1, 1, 2, bad));
        }
        Reject<ArgumentException>(() => view.Camera(30, 20, rotation: float.NaN));
        Reject<ArgumentException>(() => view.ToScreen.Sprite(1, 2, 3, 4, anchorY: float.NaN));
        Reject<OverflowException>(() => Affine2D.Local(float.MaxValue, 0).Map(float.MaxValue, 1, out _, out _));
        var singular = new Affine2D(1, 2, 0, 2, 4, 0);
        Check(!singular.TryInverse(1, 1, out float x, out float y) && x == 0 && y == 0);
        Check(!Affine2D.Identity.TryInverse(0, float.NaN, out x, out y) && x == 0 && y == 0);
        Check(!Affine2D.Local(0, 0, scaleX: float.Epsilon).TryInverse(10, 1, out x, out y)
              && x == 0 && y == 0);
    }

    public static void Main()
    {
        Viewports();
        Mapping();
        Submission();
        Invalid();
        Console.WriteLine("PASS Spatial CPU viewport, camera, hierarchy, inverse, sprite commands and failure recovery");
    }
}
