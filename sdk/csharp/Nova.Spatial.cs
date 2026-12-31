#nullable enable

using System;

namespace Nova.Gameplay;

/// <summary>
/// Two affine rows in GameFrame.Transform order. Parent * child applies the child
/// first. Positions are measured from the top left, positive Y down. All angles
/// are clockwise radians. No frame or object references are retained.
/// </summary>
public readonly struct Affine2D
{
    public float M00 { get; }
    public float M01 { get; }
    public float X { get; }
    public float M10 { get; }
    public float M11 { get; }
    public float Y { get; }
    public static Affine2D Identity => new(1, 0, 0, 0, 1, 0);

    public Affine2D(float m00, float m01, float x, float m10, float m11, float y)
    {
        if (!float.IsFinite(m00) || !float.IsFinite(m01) || !float.IsFinite(x) ||
            !float.IsFinite(m10) || !float.IsFinite(m11) || !float.IsFinite(y))
            throw new ArgumentException("Affine coefficients must be finite.");
        M00 = m00;
        M01 = m01;
        X = x;
        M10 = m10;
        M11 = m11;
        Y = y;
    }

    /// <summary>Scale on local axes, rotate around the origin, then translate. Negative scale mirrors an axis.</summary>
    public static Affine2D Local(float x, float y, float rotation = 0, float scaleX = 1, float scaleY = 1)
    {
        var (s, c) = MathF.SinCos(rotation);
        return new(c * scaleX, -s * scaleY, x, s * scaleX, c * scaleY, y);
    }

    // Accumulate in double so cancellation of large terms can still produce a
    // representable coordinate. GPU commands and all stored values use floats.
    private static float Dot(float a, float b, float x, float y, float offset = 0)
    {
        float value = (float)((double)a * x + (double)b * y + offset);
        if (!float.IsFinite(value)) throw new OverflowException("Coordinate outside the finite sprite range.");
        return value;
    }

    public static Affine2D operator *(Affine2D parent, Affine2D child) => new(
        Dot(parent.M00, parent.M01, child.M00, child.M10),
        Dot(parent.M00, parent.M01, child.M01, child.M11),
        Dot(parent.M00, parent.M01, child.X, child.Y, parent.X),
        Dot(parent.M10, parent.M11, child.M00, child.M10),
        Dot(parent.M10, parent.M11, child.M01, child.M11),
        Dot(parent.M10, parent.M11, child.X, child.Y, parent.Y));

    public void Map(float x, float y, out float mappedX, out float mappedY)
    {
        if (!float.IsFinite(x) || !float.IsFinite(y)) throw new ArgumentException("Point must be finite.");
        float u = Dot(M00, M01, x, y, X);
        float v = Dot(M10, M11, x, y, Y);
        mappedX = u;
        mappedY = v;
    }

    private double Determinant => (double)M00 * M11 - (double)M01 * M10;

    /// <summary>Reverse a mapped point without clipping. Singular transforms and invalid results return false and zero.</summary>
    public bool TryInverse(float x, float y, out float localX, out float localY)
    {
        localX = localY = 0;
        double det = Determinant;
        if (det == 0 || !float.IsFinite(x) || !float.IsFinite(y)) return false;
        double dx = (double)x - X, dy = (double)y - Y;
        float u = (float)((M11 * dx - M01 * dy) / det);
        float v = (float)((M00 * dy - M10 * dx) / det);
        if (!float.IsFinite(u) || !float.IsFinite(v)) return false;
        localX = u;
        localY = v;
        return true;
    }

    /// <summary>
    /// Map the sprite unit square into this coordinate system. The normalized
    /// anchor (default centre) lands on (x, y). Use (0, 0) for the top left.
    /// TryInverse on the result gives UV coordinates for local hit testing.
    /// </summary>
    public Affine2D Sprite(float x, float y, float width, float height, float rotation = 0,
                           float anchorX = 0.5f, float anchorY = 0.5f)
    {
        if (!(float.IsFinite(width) && width > 0)) throw new ArgumentOutOfRangeException(nameof(width));
        if (!(float.IsFinite(height) && height > 0)) throw new ArgumentOutOfRangeException(nameof(height));
        return this * Local(x, y, rotation, width, height) * Local(-anchorX, -anchorY);
    }

    /// <summary>Append one anchored sprite. The caller owns draw order and clipping.</summary>
    public void Draw(ref GameFrame frame, uint tag, float x, float y, float width, float height,
                     uint rgba = 0xffffffff, uint texture = 0, uint objectId = 0,
                     float rotation = 0, float anchorX = 0.5f, float anchorY = 0.5f)
    {
        var m = Sprite(x, y, width, height, rotation, anchorX, anchorY);
        if (m.Determinant == 0) throw new InvalidOperationException("Cannot draw a collapsed sprite.");
        // A finite origin and finite axes alone do not guarantee finite corners.
        m.Map(1, 0, out _, out _);
        m.Map(0, 1, out _, out _);
        m.Map(1, 1, out _, out _);
        frame.Transform(tag, m.M00, m.M01, m.X, m.M10, m.M11, m.Y, rgba, texture, objectId);
    }
}

/// <summary>
/// Fit an unrotated design rectangle into a render target, centred with uniform
/// scale. Recreate on resize. This is a coordinate mapping, not a GPU scissor.
/// </summary>
public readonly struct Viewport2D
{
    public float Width { get; }
    public float Height { get; }
    public float Scale { get; }
    public float OffsetX { get; }
    public float OffsetY { get; }
    private readonly float right, bottom;

    public Viewport2D(uint pixelWidth, uint pixelHeight, float width, float height)
    {
        if (pixelWidth == 0) throw new ArgumentOutOfRangeException(nameof(pixelWidth));
        if (pixelHeight == 0) throw new ArgumentOutOfRangeException(nameof(pixelHeight));
        if (!(float.IsFinite(width) && width > 0)) throw new ArgumentOutOfRangeException(nameof(width));
        if (!(float.IsFinite(height) && height > 0)) throw new ArgumentOutOfRangeException(nameof(height));
        Width = width;
        Height = height;
        double sx = (double)pixelWidth / width, sy = (double)pixelHeight / height;
        Scale = (float)Math.Min(sx, sy);
        OffsetX = sx <= sy ? 0 : (float)((pixelWidth - width * sy) / 2);
        OffsetY = sy <= sx ? 0 : (float)((pixelHeight - height * sx) / 2);
        // The rounded scale can shift an edge by an ulp. Bound hit testing by
        // both the physical target and the same projected edge as Px and Py.
        right = Math.Min(pixelWidth, (float)((double)width * Scale + OffsetX));
        bottom = Math.Min(pixelHeight, (float)((double)height * Scale + OffsetY));
        if (!float.IsFinite(Scale) || Scale <= 0 || right <= OffsetX || bottom <= OffsetY)
            throw new ArgumentException("Viewport cannot be represented in screen coordinates.");
    }

    /// <summary>Design coordinates to target pixels, before any camera movement.</summary>
    public Affine2D ToScreen => Scale > 0
        ? new(Scale, 0, OffsetX, 0, Scale, OffsetY)
        : throw new InvalidOperationException("Uninitialized viewport.");

    public float Px(float x)
    {
        ToScreen.Map(x, 0, out float pixel, out _);
        return pixel;
    }

    public float Py(float y)
    {
        ToScreen.Map(0, y, out _, out float pixel);
        return pixel;
    }

    /// <summary>Map a pixel to design units. Exclude letterbox bars and right/bottom edges.</summary>
    public bool TryUnproject(float x, float y, out float designX, out float designY)
    {
        designX = designY = 0;
        if (!(x >= OffsetX && x < right && y >= OffsetY && y < bottom)) return false;
        if (!ToScreen.TryInverse(x, y, out float u, out float v) || u >= Width || v >= Height) return false;
        designX = u;
        designY = v;
        return true;
    }

    /// <summary>
    /// Map world positions through a camera centred on the given world point.
    /// Increasing zoom magnifies the scene. Turning the camera clockwise rotates
    /// the scene counterclockwise. Use TryUnproject to reject bars before
    /// calling TryInverse on the returned matrix with the original pixel.
    /// </summary>
    public Affine2D Camera(float centerX, float centerY, float zoom = 1, float rotation = 0)
    {
        if (!(float.IsFinite(zoom) && zoom > 0)) throw new ArgumentOutOfRangeException(nameof(zoom));
        var camera = ToScreen * (Affine2D.Local(Width / 2, Height / 2, -rotation, zoom, zoom)
                               * Affine2D.Local(-centerX, -centerY));
        if (camera.M00 == 0 && camera.M10 == 0) throw new ArgumentOutOfRangeException(nameof(zoom));
        return camera;
    }
}
