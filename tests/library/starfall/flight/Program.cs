using System;
using Desktop;
using Nova.Gameplay;

// Inspect the actual managed command buffer. No native host, device or GPU is used.
var sim = new Simulation();
var flight = new Flight();
uint[] input = new uint[9 + 64 * 4];
uint[] words = new uint[GameFrame.HeaderWords + GameFrame.MaxSprites * GameFrame.SpriteWords];
uint[] paused = new uint[words.Length];
int frames = 0, peak = 0, peakSparks = 0, events = 0;

static void Check(bool ok, string reason)
{
    if (!ok) throw new InvalidOperationException(reason);
}

static bool Same(float a, float b) => MathF.Abs(a - b) < 0.001f;

foreach (var (width, height) in new[] { (960u, 540u), (2520u, 1080u), (480u, 800u) })
{
    Viewport view = new(width, height);
    input[1] = width;
    input[2] = height;
    foreach (int hz in new[] { 10, 30, 60, 144 })
    foreach (bool steer in new[] { true, false })
    {
        sim.Reset();
        flight.Reset();
        int step = 0;
        while (!sim.Lost && !sim.Won)
        {
            Check(step < hz * 26, "Unfinished round");
            if (steer && sim.SafeLane >= 0) sim.Select(sim.SafeLane);
            float dt = 1f / hz;
            sim.Step(dt);
            Array.Clear(words);
            GameFrame frame = new(default, 0, 0, input, words);
            flight.Draw(ref frame, view, sim, dt);
            Check(frame.SpriteCount <= 78, "Flight consumed the HUD budget");
            peak = Math.Max(peak, frame.SpriteCount);
            int objects = 0, sparks = 0, shield = 0;
            bool ship = false;
            for (int i = 0; i < frame.SpriteCount; i++)
            {
                int p = GameFrame.HeaderWords + i * GameFrame.SpriteWords;
                uint tag = words[p + 7], texture = words[p + 8], id = words[p + 9];
                Check(texture < 6 && tag is >= 2000 and < 3000, "Unexpected flight command");
                if (tag >= 2800)
                {
                    Check(texture == 5 && id == 0, "Particle must use a transient spark");
                    ++sparks;
                }
                if (tag is >= 2010 and < 2018) ++shield;
                if (id == 0) continue;
                ++objects;
                if (id == sim.PlayerId)
                {
                    float cx = BitConverter.UInt32BitsToSingle(words[p + 2])
                        + BitConverter.UInt32BitsToSingle(words[p]) * 0.5f;
                    float cy = BitConverter.UInt32BitsToSingle(words[p + 5])
                        + BitConverter.UInt32BitsToSingle(words[p + 4]) * 0.5f;
                    Check(!ship && texture == 1 && Same(cx, view.Px(sim.PlayerX))
                          && Same(cy, view.Py(Simulation.PlayerY)), "Wrong ship identity or projection");
                    ship = true;
                    continue;
                }
                bool live = false;
                foreach (var body in sim.Bodies) live |= body.Id == id;
                Check(live, "Retired object still visible");
            }
            // GameFrame rejects duplicate object IDs before appending a command.
            Check(objects == sim.Bodies.Length + 1 && ship, "Missing World object");
            Check(shield == (sim.Shield ? 8 : 0), "Shield state diverged");
            Check(step != 0 || sparks == 0, "Restart inherited particles");
            Check(sim.Effects.IsEmpty || sparks > 0, "No particles on impact");
            foreach (var hit in sim.Effects) events |= 1 << (int)hit.Kind;
            peakSparks = Math.Max(peakSparks, sparks);

            Array.Clear(paused);
            GameFrame freeze = new(default, 0, 0, input, paused);
            flight.Draw(ref freeze, view, sim, 0);
            Check(words.AsSpan().SequenceEqual(paused), "Animation or effect advanced during pause");
            ++step;
            ++frames;
        }
        Check(sim.Won == steer, "Unexpected ending");
    }
}
Check(events == 15, "Did not exercise all four effect types");
Console.WriteLine($"PASS CPU frames={frames} pauses={frames} maxFlight={peak}/78 maxSparks={peakSparks} events={events}");
