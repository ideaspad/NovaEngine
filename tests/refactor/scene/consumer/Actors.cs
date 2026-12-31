#if USE_SCENE
#nullable enable

using System;
using Nova.Gameplay;

namespace Compare;

internal sealed class Actors
{
    private const float StepSeconds = 1f / 60;

    private sealed class Motion : Behaviour
    {
        internal uint Index;
        internal uint Updates, Destroyed;

        protected override void Update(float dt)
        {
            if (dt != StepSeconds) throw new InvalidOperationException("Unexpected simulation step");
            ++Updates;
            float x = 2 + 12 * (Index % 3) + Updates % 2;
            Transform.LocalMatrix = new Affine2D(36, 0, x, 0, 24, 12);
        }

        protected override void OnDestroy() => ++Destroyed;
    }

    private readonly World world;
    private readonly Motion[] items;
    private uint step;
    public int Count => items.Length;

    public Actors(World world, uint count)
    {
        if (count is 0 or > GameFrame.MaxSprites) throw new ArgumentOutOfRangeException(nameof(count));
        this.world = world;
#if MIXED
        items = new Motion[1];
#else
        items = new Motion[count];
#endif
        for (uint i = 0; i < items.Length; ++i)
        {
            GameObject actor = world.Create("actor", obj => obj.AddComponent<Motion>().Index = i);
            items[i] = actor.GetRequiredComponent<Motion>();
        }
    }

    public void Advance(uint state)
    {
        if (state != step + 1 || state > 0xffffff)
            throw new InvalidOperationException("Unexpected actor step");
        world.Advance(StepSeconds);
        Verify(state);
        step = state;
    }

    private void Verify(uint state)
    {
        if (world.Count != Count) throw new InvalidOperationException("Unexpected scene population");
        foreach (Motion item in items)
            if (!item.IsAlive || item.Updates != state || item.Destroyed != 0)
                throw new InvalidOperationException("Actor skipped or repeated an update");
    }

    public void Draw(ref GameFrame frame, uint index)
    {
        Motion item = items[index];
        if (step == 0 || item.Updates != step) throw new InvalidOperationException("Actor not ready");
        Affine2D m = item.Transform.WorldMatrix;
        uint id = item.Index + 1;
        frame.Transform((item.Updates << 8) | id, m.M00, m.M01, m.X, m.M10, m.M11, m.Y,
                        0xffffff80, texture: 0, objectId: id);
    }

    // Two separate game instances use the same producer as the measured game.
    private sealed class Preview : SceneGame2D
    {
        internal readonly Actors Group;

        public Preview() => Group = new Actors(DefaultWorld, 3);

        internal void Tick()
        {
            try { Group.Advance(Group.step + 1); }
            finally { DefaultWorld.EndFrame(); }
        }

        public override void Update(ref GameFrame frame)
        {
            Tick();
            for (uint i = 0; i < Group.Count; ++i) Group.Draw(ref frame, i);
        }
    }

    public static void CheckIsolation()
    {
        var first = new Preview();
        var second = new Preview();
        try
        {
            if (first.DefaultWorld == second.DefaultWorld)
                throw new InvalidOperationException("Shared default world");
            first.Tick();
            first.Tick();
            second.Group.Verify(0);
            second.Tick();
            first.Group.Verify(2);
            first.Stop(default);
            foreach (Motion actor in first.Group.items)
                if (actor.IsAlive || actor.Destroyed != 1) throw new InvalidOperationException("Incomplete stop");
            second.Group.Verify(1);
            second.Tick();
        }
        finally
        {
            first.Stop(default);
            second.Stop(default);
        }
    }
}
#endif
