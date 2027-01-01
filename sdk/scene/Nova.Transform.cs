#nullable enable

using System;
using System.Buffers;
using System.Collections.Generic;
using System.Numerics;

namespace Nova.Gameplay;

/// <summary>One local affine transform per object. World matrices apply the child first.</summary>
public sealed class Transform
{
    private readonly List<Transform> children = new();
    private Affine2D local = Affine2D.Identity;

    internal Transform(GameObject owner) => GameObject = owner;
    internal IReadOnlyList<Transform> Children => children;

    public GameObject GameObject { get; }
    public Transform? Parent { get; private set; }
    public Affine2D WorldMatrix { get; private set; } = Affine2D.Identity;

    public Affine2D LocalMatrix
    {
        get => local;
        set
        {
            GameObject.RequireWritable();
            Apply(Parent, value);
        }
    }

    public Vector2 LocalPosition
    {
        get => new(local.X, local.Y);
        set
        {
            GameObject.RequireWritable();
            Move(value);
        }
    }

    public Vector2 Position
    {
        get => new(WorldMatrix.X, WorldMatrix.Y);
        set
        {
            GameObject.RequireWritable();
            if (!float.IsFinite(value.X) || !float.IsFinite(value.Y))
                throw new ArgumentException("Position must be finite.", nameof(value));
            Move(Parent == null ? value : Inverse(Parent.WorldMatrix, value), value);
        }
    }

    private void Move(Vector2 position, Vector2? target = null) =>
        Apply(Parent, new(local.M00, local.M01, position.X, local.M10, local.M11, position.Y), target: target);

    // SceneBuilder creates parents before their children. Only a new leaf can
    // enter this private hierarchy. Activation waits for the whole group.
    internal void AttachCandidate(Transform? parent)
    {
        GameObject.RequireWritable();
        if (GameObject.Published || Parent != null || children.Count != 0)
            throw new InvalidOperationException("A fresh candidate is required.");
        if (parent == null) return;
        if (parent == this || parent.GameObject.Published || parent.GameObject.World != GameObject.World)
            throw new InvalidOperationException("Expected a parent in the same private group.");
        parent.GameObject.RequireWritable();
        Apply(parent, local);
    }

    /// <summary>Preserve the full world matrix by default, including reflection and shear.</summary>
    public void SetParent(Transform? parent, bool worldPositionStays = true)
    {
        GameObject.RequireWritable();
        if (!GameObject.Published || parent is { GameObject.Published: false })
            throw new InvalidOperationException("A private candidate cannot change hierarchy.");
        if (parent == Parent) return;
        if (parent != null)
        {
            if (parent.GameObject.World != GameObject.World)
                throw new InvalidOperationException("Cannot parent across worlds.");
            parent.GameObject.RequireWritable();
            // A new leaf cannot have descendants. Building a deep chain stays linear.
            if (parent == this || children.Count != 0)
                for (Transform? node = parent; node != null; node = node.Parent)
                    if (node == this) throw new InvalidOperationException("Parenting would create a cycle.");
        }

        var next = local;
        if (worldPositionStays)
            next = parent == null ? WorldMatrix : RelativeTo(parent.WorldMatrix, WorldMatrix);
        Apply(parent, next, worldPositionStays);
        GameObject.RefreshHierarchy();
    }

    private static int Orientation(Affine2D basis) =>
        Math.Sign((double)basis.M00 * basis.M11 - (double)basis.M01 * basis.M10);

    private static Vector2 Inverse(Affine2D basis, Vector2 point)
    {
        if (basis.TryInverse(point.X, point.Y, out var x, out var y)) return new(x, y);
        if (Orientation(basis) == 0)
            throw new InvalidOperationException("The parent world matrix is singular.");
        throw new OverflowException("Local transform exceeds the finite coordinate range.");
    }

    private static Affine2D RelativeTo(Affine2D parent, Affine2D world)
    {
        // Solve the two axes as vectors and the origin as a point. Subtracting
        // translated endpoints would lose small axes at large world positions.
        var linear = new Affine2D(parent.M00, parent.M01, 0, parent.M10, parent.M11, 0);
        var x = Inverse(linear, new(world.M00, world.M10));
        var y = Inverse(linear, new(world.M01, world.M11));
        var origin = Inverse(parent, new(world.X, world.Y));
        return new(x.X, y.X, origin.X, x.Y, y.Y, origin.Y);
    }

    // Check the stored float result after recomposition. Even a nearly singular
    // parent can have an exact solution for a particular axis or point.
    private const double Tolerance = 8.0 / (1 << 23);

    private static bool MatchesAxis(float x, float y, float expectedX, float expectedY)
    {
        // Each column has its own scale. A long axis cannot hide a lost short one.
        double limit = Tolerance * Math.Max(Math.Abs(expectedX), Math.Abs(expectedY));
        return Math.Abs((double)x - expectedX) <= limit && Math.Abs((double)y - expectedY) <= limit;
    }

    private const double MaxShift = 1.0 / 4096;

    private static double PositionLimit(float value) => Tolerance * Math.Max(1, Math.Abs(value));

    // Half the spacing at the solved float's exponent, including zero and subnormals.
    private static double HalfUlp(float value) => Math.ScaleB(1, Math.Max(-126, MathF.ILogB(value)) - 24);

    private static double CheckCoordinate(float result, float expected, double rounding)
    {
        double shift = (double)result - expected;
        if (Math.Abs(shift) > Math.Max(PositionLimit(expected), Math.Min(MaxShift, rounding)))
            throw new OverflowException("World position cannot be represented under this parent.");
        return Math.Abs(shift) <= MaxShift ? shift : 0;
    }

    private static (double X, double Y) CheckPosition(Affine2D parent, Affine2D solved,
                                                     Affine2D result, Vector2 expected)
    {
        // At the world origin, rounding a large local offset can dominate the
        // result. Project the two local rounding bounds through the parent.
        double x = HalfUlp(solved.X), y = HalfUlp(solved.Y);
        return (CheckCoordinate(result.X, expected.X, Math.Abs(parent.M00) * x + Math.Abs(parent.M01) * y),
                CheckCoordinate(result.Y, expected.Y, Math.Abs(parent.M10) * x + Math.Abs(parent.M11) * y));
    }

    private static bool Moved(float result, float expected, double shift)
    {
        // Descendants can share the root's actual displacement once. They do
        // not inherit its error budget or accumulate a new one on each link.
        double delta = (double)result - expected;
        return Math.Min(Math.Abs(delta), Math.Abs(delta - shift)) > PositionLimit(expected);
    }

    private static void CheckBasis(Affine2D result, Affine2D expected)
    {
        if (!MatchesAxis(result.M00, result.M10, expected.M00, expected.M10) ||
            !MatchesAxis(result.M01, result.M11, expected.M01, expected.M11) ||
            Orientation(result) != Orientation(expected))
            throw new OverflowException("World basis cannot be represented under this parent.");
    }

    private readonly record struct Pending(Transform Node, Affine2D Matrix);

    private void Apply(Transform? parent, Affine2D candidate, bool preserve = false, Vector2? target = null)
    {
        var world = parent == null ? candidate : parent.WorldMatrix * candidate;
        if (preserve) CheckBasis(world, WorldMatrix);
        (double X, double Y) shift = default;
        if (parent != null && (preserve || target.HasValue))
            shift = CheckPosition(parent.WorldMatrix, candidate, world, target ?? Position);
        Pending[]? pending = null;
        int count = 0;
        try
        {
            // Preflight all affected world matrices before changing either
            // parent list. A distant overflow must leave the entire tree intact.
            if (children.Count != 0)
            {
                pending = ArrayPool<Pending>.Shared.Rent(checked(children.Count + 1));
                pending[count++] = new(this, world);
                for (int i = 0; i < count; i++)
                {
                    var (node, basis) = pending[i];
                    int required = checked(count + node.children.Count);
                    if (required > pending.Length)
                    {
                        var larger = ArrayPool<Pending>.Shared.Rent(required);
                        Array.Copy(pending, larger, count);
                        ArrayPool<Pending>.Shared.Return(pending, clearArray: true);
                        pending = larger;
                    }
                    foreach (var child in node.children)
                    {
                        var next = basis * child.local;
                        if (preserve)
                        {
                            var prior = child.WorldMatrix;
                            CheckBasis(next, prior);
                            if (Moved(next.X, prior.X, shift.X) || Moved(next.Y, prior.Y, shift.Y))
                                throw new OverflowException("Descendant world position would change.");
                        }
                        pending[count++] = new(child, next);
                    }
                }
            }

            if (Parent != parent)
            {
                parent?.children.Add(this);
                Parent?.children.Remove(this);
                Parent = parent;
            }
            local = candidate;
            WorldMatrix = world;
            for (int i = 1; i < count; i++)
                pending![i].Node.WorldMatrix = pending[i].Matrix;
        }
        finally
        {
            if (pending != null) ArrayPool<Pending>.Shared.Return(pending, clearArray: true);
        }
    }

    // Retirement already owns dispatch. Preserve the last world pose for readers.
    internal void Detach()
    {
        Parent?.children.Remove(this);
        Parent = null;
        local = WorldMatrix;
    }
}

public sealed partial class Scene
{
    /// <summary>
    /// Replace the caller's list with this scene's live objects, including inactive
    /// ones, in ascending ID order. Call on the world thread. Preallocate capacity
    /// for repeated scans. Membership stays fixed until you refill or edit the list.
    /// Check IsAlive before using references retained across scene changes.
    /// </summary>
    public void GetObjects(List<GameObject> destination)
    {
        ArgumentNullException.ThrowIfNull(destination);
        if (!World.OnOwnerThread)
            throw new InvalidOperationException("Scene enumeration requires the owning thread.");
        World.Owned(this, rootsOnly: false, destination);
    }
}
