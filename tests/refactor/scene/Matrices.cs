#nullable enable

using System;
using System.Numerics;
using Nova.Gameplay;

internal static class Matrices
{
    private const int Depth = 8192;
    private const float MaxTranslationError = 1f / 4096;
    private sealed class Marker : Component { }

    private static void Check(bool ok, string message)
    {
        if (!ok) throw new InvalidOperationException(message);
    }

    // System.Numerics uses row vectors. Transpose at the boundary, so the
    // independent reference applies child * parent in that order.
    private static Affine2D Affine(Matrix3x2 m) => new(m.M11, m.M21, m.M31, m.M12, m.M22, m.M32);
    private static Matrix3x2 Rows(Affine2D m) => new(m.M00, m.M10, m.M01, m.M11, m.X, m.Y);

    private static Transform Node(World world, string name, Matrix3x2 local, Transform? parent = null)
    {
        Transform node = world.Create(name).Transform;
        node.LocalMatrix = Affine(local);
        if (parent != null) node.SetParent(parent, false);
        return node;
    }

    // Use exact equality for cases with representable coefficients and inverses.
    private static void Expect(Transform node, Transform? parent, Matrix3x2 local, Matrix3x2 world, string step)
    {
        Check(node.Parent == parent, $"{step}: wrong parent");
        Check(Rows(node.LocalMatrix) == local && node.LocalPosition == local.Translation,
              $"{step}: expected local {local}, got {Rows(node.LocalMatrix)}");
        Check(Rows(node.WorldMatrix) == world && node.Position == world.Translation,
              $"{step}: expected world {world}, got {Rows(node.WorldMatrix)}");
    }

    private static void Reject<T>(string step, Action write, params Transform[] watched) where T : Exception
    {
        static (Transform?, Matrix3x2, Matrix3x2) Capture(Transform node) =>
            (node.Parent, Rows(node.LocalMatrix), Rows(node.WorldMatrix));
        var before = Array.ConvertAll(watched, Capture);
        try { write(); }
        catch (T)
        {
            for (int i = 0; i < watched.Length; ++i)
                Check(Capture(watched[i]) == before[i], $"{step}: changed {watched[i].GameObject.Name} on failure");
            return;
        }
        throw new InvalidOperationException($"{step}: expected {typeof(T).Name}");
    }

    private static void Reparent()
    {
        using var world = new World();
        var original = new Matrix3x2(0, 4, -2, 1, 15, -7);
        var root = new Matrix3x2(0, -1, 1, 0, -5, 9);
        var target = new Matrix3x2(-2, 0, 1, 4, 12, 3);
        var local = new Matrix3x2(2, -1, 3, 4, 5, -2);
        var tip = new Matrix3x2(1, -3, 2, 2, -1, 6);
        Transform old = Node(world, "old", original);
        Transform pivot = Node(world, "pivot", root);
        Transform next = Node(world, "next", target, pivot);
        Transform child = Node(world, "child", local, old);
        Transform leaf = Node(world, "leaf", tip, child);
        Check(child.GameObject.Transform == child && child.GameObject.AddComponent<Marker>().Transform == child,
              "GameObject and component disagree about transform ownership");
        var prior = local * original;
        Expect(child, old, local, prior, "attach preserving local");
        Expect(leaf, child, tip, tip * prior, "first composition");

        // A reflected, sheared parent below a rotated ancestor requires the
        // whole inverse. Preserving only the translated origin loses the basis.
        Check(Matrix3x2.Invert(target * root, out Matrix3x2 inverse), "invalid reference fixture");
        child.SetParent(next);
        local = prior * inverse;
        Expect(child, next, local, prior, "keep world");
        old.LocalPosition = new Vector2(100, 200);
        Expect(leaf, child, tip, tip * prior, "former parent detached");

        var position = new Vector2(-9, 15);
        child.Position = position;
        local.Translation = Vector2.Transform(position, inverse);
        prior.Translation = position;
        Expect(child, next, local, prior, "write world position");
        Expect(leaf, child, tip, tip * prior, "world position propagated");
        local.Translation = child.LocalPosition = new Vector2(4, -8);
        root.Translation = pivot.LocalPosition = new Vector2(6, 2);
        var moved = local * (target * root);
        Expect(child, next, local, moved, "write local and move ancestor");
        Expect(leaf, child, tip, tip * moved, "descendant follows new parent");
        child.SetParent(null);
        Expect(child, null, moved, moved, "detach preserving world");
    }

    private static void InvalidLinks()
    {
        using var world = new World();
        using var other = new World();
        Transform a = world.Create("root").Transform;
        Transform foreign = other.Create("root").Transform;
        Expect(a, null, Matrix3x2.Identity, Matrix3x2.Identity, "default");
        Transform b = Node(world, "middle", Matrix3x2.CreateTranslation(3, 4), a);
        Transform c = Node(world, "end", Matrix3x2.CreateTranslation(5, -2), b);
        Reject<InvalidOperationException>("foreign", () => b.SetParent(foreign), a, b, c, foreign);
        Reject<InvalidOperationException>("foreign local", () => a.SetParent(foreign, false), a, b, c, foreign);
        Reject<InvalidOperationException>("self", () => b.SetParent(b), a, b, c);
        Reject<InvalidOperationException>("ancestor cycle", () => a.SetParent(c, false), a, b, c);
        var candidate = world.Create("candidate", obj =>
        {
            Reject<InvalidOperationException>("private child", () => obj.Transform.SetParent(a), a, b, c);
            Reject<InvalidOperationException>("private parent", () => c.SetParent(obj.Transform), a, b, c);
            Check(obj.Transform.Parent == null, "candidate linked before publication");
        });
        Transform stale = candidate.Transform;
        stale.SetParent(a, false);
        candidate.Destroy();
        Reject<InvalidOperationException>("dead parent", () => c.SetParent(stale), a, b, c);
        Reject<InvalidOperationException>("dead matrix", () => stale.LocalMatrix = Affine2D.Identity, a);
        Reject<InvalidOperationException>("dead position", () => stale.Position = Vector2.One, a);
        world.EndFrame();
        Reject<InvalidOperationException>("dead child", () => stale.SetParent(a), a, b, c);
        Reject<InvalidOperationException>("dead local", () => stale.LocalPosition = Vector2.One, a);
        a.Position = new Vector2(1, -2);
        Check(c.Position == new Vector2(9, 0), "valid update after rejected parent changes");
    }

    private static void Inverses()
    {
        using var world = new World();
        var collapsed = new Matrix3x2(2, 3, 4, 6, 11, -3);
        var local = Matrix3x2.CreateTranslation(3, 6);
        Transform singular = Node(world, "singular", collapsed);
        Transform original = Node(world, "old", Matrix3x2.CreateScale(-1, 2));
        Transform moving = Node(world, "moving", local, original);
        Transform tip = Node(world, "tip", Matrix3x2.CreateTranslation(1, 1), moving);
        Reject<InvalidOperationException>("singular target", () => moving.SetParent(singular),
                                          original, singular, moving, tip);
        original.LocalPosition = new Vector2(5, 6);
        Check(tip.Position == new Vector2(1, 20), "old parent lost child on inverse failure");
        moving.SetParent(singular, false);
        Expect(moving, singular, local, local * collapsed, "no inverse needed");
        Reject<InvalidOperationException>("singular position", () => moving.Position = Vector2.One,
                                          singular, moving, tip);
        moving.SetParent(null);
        Expect(moving, null, local * collapsed, local * collapsed, "detach from singular parent");

        // The determinant is 2^-160, which underflows in float. Both the
        // inverse and the requested final transform are representable.
        float small = MathF.ScaleB(1, -80);
        Transform tiny = Node(world, "tiny", Matrix3x2.CreateScale(small));
        moving.LocalMatrix = Affine2D.Identity;
        moving.SetParent(tiny);
        Expect(moving, tiny, Matrix3x2.CreateScale(1 / small), Matrix3x2.Identity, "small determinant");
        moving.Position = new Vector2(1, -2);
        Check(moving.LocalPosition == new Vector2(1 / small, -2 / small), "inverse of small parent");
    }

    private static void Precision()
    {
        using var world = new World();
        Transform parent = world.Create("near singular").Transform;
        Transform child = world.Create("child").Transform;
        Transform leaf = Node(world, "leaf", Matrix3x2.CreateTranslation(1, 0), child);
        parent.LocalMatrix = new Affine2D(1, 1, 0, 1, MathF.BitIncrement(1f), 0);
        child.LocalMatrix = new Affine2D(1, 0, 0, -1, 1, 0);
        Check(leaf.Position == new Vector2(1, -1), "wrong initial leaf position");

        // The required first local axis starts with 16777217. Rounding to
        // float collapses the world basis and shifts the leaf to (0, -2).
        Reject<OverflowException>("lossy reparent", () => child.SetParent(parent), parent, child, leaf);
        child.LocalMatrix = Affine2D.Identity;
        child.SetParent(parent);
        var exact = new Matrix3x2(8388609, -8388608, -8388608, 8388608, 0, 0);
        Expect(child, parent, exact, Matrix3x2.Identity, "representable inverse on the same parent");
        Check(leaf.Position == Vector2.UnitX, "representable reparent moved the leaf");

        child.SetParent(null);
        child.SetParent(parent, false);
        Reject<OverflowException>("lossy position", () => child.Position = new Vector2(1, -1),
                                  parent, child, leaf);
        child.Position = Vector2.UnitX;
        Check(child.LocalPosition == new Vector2(8388609, -8388608) && child.Position == Vector2.UnitX &&
              leaf.Position == new Vector2(2, 1), "representable position after precision failure");
    }

    private static void DescendantPrecision()
    {
        using var world = new World();
        Transform parent = Node(world, "parent", new Matrix3x2(1, 1, 1, 6, 0, 0));
        Transform child = world.Create("child").Transform;
        Transform leaf = Node(world, "leaf", new Matrix3x2(1, 1, 1, MathF.BitDecrement(1f), 0, 0), child);
        // Rounding just the final coefficient to 1 would make the leaf singular.
        Reject<OverflowException>("lost descendant rank", () => child.SetParent(parent), parent, child, leaf);

        // An ordinary inverse with denominator seven introduces a small
        // off-diagonal error. A distant leaf amplifies it beyond the limit.
        parent.LocalMatrix = new Affine2D(3, 1, 0, -1, 2, 0);
        leaf.LocalMatrix = Affine2D.Identity;
        leaf.LocalPosition = new Vector2(0, 4096);
        Reject<OverflowException>("lossy descendant", () => child.SetParent(parent), parent, child, leaf);
        leaf.LocalPosition = Vector2.UnitY;
        child.SetParent(parent);
        Matrix3x2 result = Rows(child.WorldMatrix);
        Check(child.Parent == parent && MathF.Abs(result.M11 - 1) <= 1e-6f && MathF.Abs(result.M22 - 1) <= 1e-6f &&
              MathF.Abs(result.M12) <= 1e-6f && MathF.Abs(result.M21) <= 1e-6f &&
              result.Translation == Vector2.Zero && Vector2.Distance(leaf.Position, Vector2.UnitY) <= 1e-6f,
              "ordinary rounding should preserve the subtree");
    }

    private static void ScreenRotations()
    {
        foreach (var center in new[] { new Vector2(960, 540), new Vector2(1920, 1080) })
        foreach (float angle in new[] { MathF.PI / 4, MathF.PI / 2, MathF.PI })
        {
            using var world = new World();
            Transform parent = world.Create("screen").Transform;
            parent.LocalMatrix = Affine2D.Local(center.X, center.Y, angle);
            Transform child = world.Create("origin").Transform;
            Transform leaf = Node(world, "leaf", Matrix3x2.CreateTranslation(1, 0), child);

            void CheckPose(Vector2 x, Vector2 y, string step)
            {
                Matrix3x2 m = Rows(child.WorldMatrix);
                Check(child.Parent == parent && leaf.Parent == child && leaf.LocalPosition == Vector2.UnitX &&
                      MathF.Abs(m.M31) <= MaxTranslationError && MathF.Abs(m.M32) <= MaxTranslationError &&
                      child.Position == m.Translation &&
                      Vector2.Distance(new(m.M11, m.M12), x) <= 1e-6f &&
                      Vector2.Distance(new(m.M21, m.M22), y) <= 1e-6f &&
                      Vector2.Distance(leaf.Position - child.Position, x) <= 1e-6f,
                      $"{step} at {center}, rotation {angle}: child {m}, leaf {leaf.Position}");
            }

            // Keep the subtree at the origin under a rotated 1080p or 4K screen.
            child.SetParent(parent);
            CheckPose(Vector2.UnitX, Vector2.UnitY, "reparent");
            child.LocalMatrix = Affine2D.Identity;
            Check(child.Position == center, "reset to screen center");
            child.Position = Vector2.Zero;
            var (s, c) = MathF.SinCos(angle);
            CheckPose(new(c, s), new(-s, c), "world position");
        }
    }

    private static void TranslationLimits()
    {
        using var world = new World();
        Transform parent = Node(world, "translated", Matrix3x2.CreateTranslation(8193, -8193));
        Transform child = world.Create("child").Transform;
        Transform leaf = Node(world, "leaf", Matrix3x2.CreateTranslation(1, 0), child);

        // Both targets round to the same local offset. Only one lies within
        // the allowed displacement, which the leaf shares with the root.
        float beyond = MathF.BitIncrement(MaxTranslationError);
        var edge = new Vector2(MaxTranslationError, -MaxTranslationError);
        child.Position = new Vector2(beyond, edge.Y);
        Reject<OverflowException>("reparent past limit", () => child.SetParent(parent), parent, child, leaf);
        child.Position = edge;
        child.SetParent(parent);
        Expect(child, parent, Matrix3x2.CreateTranslation(-8193, 8193), Matrix3x2.Identity, "reparent at limit");
        Check(leaf.Position == Vector2.UnitX, "leaf lost shared translation");
        child.LocalPosition = Vector2.Zero;
        Reject<OverflowException>("position past limit", () => child.Position = new Vector2(edge.X, -beyond),
                                  parent, child, leaf);
        child.Position = edge;
        Check(child.Position == Vector2.Zero && leaf.Position == Vector2.UnitX, "position at limit");

        // A finite inverse and a huge local rounding interval cannot justify
        // losing an entire world unit against a nearly singular parent.
        child.SetParent(null);
        float large = MathF.ScaleB(1, 90);
        parent.LocalMatrix = new Affine2D(1, 1, large, 1, MathF.BitIncrement(1f), large);
        child.Position = Vector2.UnitX;
        Reject<OverflowException>("distant reparent", () => child.SetParent(parent), parent, child, leaf);
        child.SetParent(parent, false);
        Reject<OverflowException>("distant position", () => child.Position = Vector2.UnitX, parent, child, leaf);
    }

    private static void NumericFailures()
    {
        using var world = new World();
        Transform root = world.Create("root").Transform;
        Transform sibling = Node(world, "sibling", Matrix3x2.CreateTranslation(1, 2), root);
        Transform middle = Node(world, "middle", Matrix3x2.Identity, root);
        Transform tip = Node(world, "limit", Matrix3x2.CreateTranslation(float.MaxValue, 0), middle);
        Transform twice = Node(world, "twice", Matrix3x2.CreateScale(2, 1));
        Transform half = Node(world, "half", Matrix3x2.CreateScale(0.5f, 1));
        foreach (float bad in new[] { float.NaN, float.PositiveInfinity, float.NegativeInfinity })
        foreach (Vector2 point in new[] { new Vector2(bad, 3), new Vector2(-2, bad) })
        {
            Reject<ArgumentException>("world position", () => middle.Position = point, root, middle, tip);
            Reject<ArgumentException>("local position", () => middle.LocalPosition = point, root, middle, tip);
        }

        // Only a late descendant overflows. Earlier siblings must retain their old world cache.
        Reject<OverflowException>("ancestor", () => root.LocalMatrix = twice.LocalMatrix, root, sibling, middle, tip);
        Reject<OverflowException>("attach subtree", () => root.SetParent(twice, false), twice, root, sibling, middle, tip);
        Reject<OverflowException>("inverse origin", () => tip.SetParent(half), half, middle, tip);
        tip.SetParent(half, false);
        Reject<OverflowException>("inverse position", () => tip.Position = new Vector2(float.MaxValue, 1), half, tip);
        tip.Position = new Vector2(4, 6);
        Check(tip.LocalPosition == new Vector2(8, 6), "failed to recover from overflow");

        // Two out-of-range products cancel before the final float conversion.
        root.LocalMatrix = new Affine2D(float.MaxValue, -float.MaxValue, 5, 0, 1, -1);
        middle.LocalMatrix = new Affine2D(2, 0, 2, 2, 1, 2);
        Check(Rows(middle.WorldMatrix) == new Matrix3x2(0, 2, -float.MaxValue, 1, 5, 1),
              "large cancelling products");
    }

    private static void DeepChain()
    {
        using var world = new World();
        Transform root = world.Create("root").Transform;
        root.LocalMatrix = new Affine2D(0, -1, 7, 1, 0, -3);
        Transform tail = root, midpoint = root;
        Matrix3x2 step = Matrix3x2.CreateTranslation(1, -2);
        for (int i = 1; i < Depth; ++i)
        {
            tail = Node(world, "link", step, tail);
            if (i == Depth / 2) midpoint = tail;
        }
        const int n = Depth - 1;
        Check(tail.Position == new Vector2(2 * n + 7, n - 3), "deep composition");
        Reject<InvalidOperationException>("deep cycle", () => root.SetParent(tail, false), root, midpoint, tail);
        root.Position = new Vector2(-4, 11);
        var expected = new Vector2(2 * n - 4, n + 11);
        Check(tail.Position == expected, "deep ancestor update");
        midpoint.SetParent(null);
        root.Position = Vector2.Zero;
        Check(tail.Position == expected, "detached branch still follows root");
        midpoint.Position += new Vector2(2, 3);
        Check(tail.Position == expected + new Vector2(2, 3), "detached branch lost descendants");
    }

    public static void Run()
    {
        Reparent();
        InvalidLinks();
        Inverses();
        Precision();
        DescendantPrecision();
        ScreenRotations();
        TranslationLimits();
        NumericFailures();
        DeepChain();
        Console.WriteLine($"Matrices keepWorld=affine rejectedWrites=atomic depth={Depth}");
    }
}
