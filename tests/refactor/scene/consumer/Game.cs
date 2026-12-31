#nullable enable

using System;
using Nova.Gameplay;
using Nova.Language;

namespace Compare;

#if USE_SCENE
internal sealed class Simulation : SceneGame2D
#else
internal sealed class Simulation : Game2D
#endif
{
    private uint state;
    private uint count;
#if USE_SCENE
    private Actors? actors;
#endif

    public override void Update(ref GameFrame frame)
    {
        // Same logical width, tag and submission order as the RFCORE-03 producer.
        if (state == 0) count = frame.Width;
        if (count is not (3 or GameFrame.MaxSprites) || frame.Width != count || frame.Height != 48 ||
            frame.SpriteCount != 0 || state >= 140)
            throw new InvalidOperationException("Unexpected input or replayed managed step.");

        ++state;
#if USE_SCENE
        try
        {
            if (actors == null)
            {
                Actors.CheckIsolation();
                actors = new Actors(DefaultWorld, count);
            }
            actors.Advance(state);
            for (uint i = 0; i < actors.Count; ++i) actors.Draw(ref frame, i);
#if MIXED
            DrawBatch(ref frame, 1);
#endif
        }
        finally { DefaultWorld.EndFrame(); }
#else
        DrawBatch(ref frame, 0);
#endif
        if (frame.SpriteCount != count)
            throw new InvalidOperationException("Missing or extra submissions.");
    }

#if !USE_SCENE || MIXED
    private void DrawBatch(ref GameFrame frame, uint first)
    {
        for (uint i = first; i < count; ++i)
        {
            uint id = i + 1;
            frame.Draw((state << 8) | id, 2 + 12 * (i % 3) + state % 2, 12, 36, 24,
                       0xffffff80, texture: 0, objectId: id);
        }
    }
#endif

#if USE_SCENE
    protected override void OnStop(Session session)
    {
#if MIXED
        const string mode = "mixed";
        const int expected = 1;
#else
        const string mode = "components";
        int expected = (int)count;
#endif
        if (actors == null || actors.Count != expected || DefaultWorld.Count != expected)
            throw new InvalidOperationException("Unexpected component ownership.");
        Report(mode, actors.Count);
    }
#else
    public override void Stop(Session session) => Report("batch", 0);
#endif

    private void Report(string mode, int components)
    {
        if (state != 140) throw new InvalidOperationException("Managed run ended early.");
        Console.WriteLine($"consumer mode={mode} count={count} components={components} frames={state}");
    }
}
