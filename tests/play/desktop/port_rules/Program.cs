using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using Nova.Application;
using Nova.Gameplay;
using Nova.Language;

internal static class Program
{
    private enum Touch { Language, Flight, PressLanguage, ReleaseLanguage }

    private static void Check(bool condition, string reason)
    {
        if (!condition) throw new InvalidDataException(reason);
    }

    private static void Reject(Action action, string reason)
    {
        try { action(); }
        catch (InvalidOperationException) { return; }
        throw new InvalidDataException("Expected rejection: " + reason);
    }

    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame Borrow(Session session, ulong now, ulong elapsed,
                                           ReadOnlySpan<uint> input, Span<uint> commands);

    // Observe the same packed input and sprite commands as the desktop adapter.
    // Neither version receives a test-only state setter or a rule-selection flag.
    private sealed class Flight : IDisposable
    {
        public readonly IApplication Game;
        private readonly int width, height;
        private readonly uint[] commands = new uint[3 + GameFrame.MaxSprites * 10];
        private readonly IncrementalHash digest = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
        private ulong clock, submission;
        private bool held;
        public float Y => Read(4, 5) + Read(4, 4) * .5f;
        public bool Chinese => Texture(7) == 8;
        public bool Flying => Texture(11) is 12 or 14;
        public bool Prompt => Find(50) >= 0;
        public int Exhaust { get; private set; }

        public Flight(Type type, StartInfo info, int w, int h)
        {
            width = w;
            height = h;
            Game = (IApplication)Activator.CreateInstance(type)!;
            Game.Start(info);
            Step();
            Check(!Flying && !Chinese && !Prompt && Exhaust == 0, "new session");
        }

        private int Find(uint tag)
        {
            for (int i = 0; i < commands[2]; ++i)
                if (commands[3 + i * 10 + 7] == tag) return 3 + i * 10;
            return -1;
        }

        private uint Texture(uint tag)
        {
            int p = Find(tag);
            Check(p >= 0, "missing texture " + tag);
            return commands[p + 8];
        }

        private float Read(uint tag, int field)
        {
            int p = Find(tag);
            Check(p >= 0, "missing sprite " + tag);
            return BitConverter.UInt32BitsToSingle(commands[p + field]);
        }

        public void Draw(int ms, params Touch[] touches)
        {
            var input = new uint[9 + 8 * touches.Length];
            input[0] = commands[0] = 0x4e470002;
            input[1] = (uint)width;
            input[2] = (uint)height;
            void Edge(bool down, bool left)
            {
                Check(held != down, "pointer order");
                held = down;
                int at = 9 + (int)input[4]++ * 4;
                input[at] = 256u | (uint)(down ? EdgeKind.Capture : EdgeKind.Uncapture);
                input[at + 1] = 1;
                input[at + 2] = (uint)(width * (left ? .25f : .75f));
                input[at + 3] = (uint)(height * .85f);
            }
            foreach (Touch touch in touches)
            {
                if (touch != Touch.ReleaseLanguage) Edge(true, touch != Touch.Flight);
                if (touch != Touch.PressLanguage) Edge(false, touch != Touch.Flight);
            }
            input[7] = held ? 2u : 0u;
            commands[1] = commands[2] = 0;
            ulong elapsed = (ulong)ms * 1_000_000;
            var frame = Borrow(default, clock += elapsed, elapsed, input, commands);
            Game.Update(ref frame);
            Exhaust = 0;
            for (int i = 0; i < frame.SpriteCount; ++i)
                if (commands[3 + i * 10 + 8] == 6) ++Exhaust;
            Check(Exhaust <= 48 && Texture(9) == (Chinese ? 10u : 9u) &&
                  Texture(11) == (Chinese ? 13u : 11u) + (Flying ? 1u : 0u), "buttons and plume");
        }

        public void Show(bool delayed = false)
        {
            if (delayed)
            {
                // The host retains the accepted commands. No update or second click is needed.
                Game.CancelInput();
                Reject(() => Game.Presented(0), "no submission");
                Reject(() => Game.Presented(submission), "old submission");
                Reject(() =>
                {
                    uint[] empty = [0x4e470002, (uint)width, (uint)height, 0, 0, 0, 0, 0, 0];
                    var scratch = Borrow(default, clock, 0, empty, new uint[commands.Length]);
                    Game.Update(ref scratch);
                }, "new input on an undisplayed frame");
#if !NOVA_PACK_ONLY
                Reject(() => Game.Inspect(), "unconfirmed language");
#endif
            }
            Game.Presented(++submission);
            digest.AppendData(MemoryMarshal.AsBytes(commands.AsSpan(0, 3 + (int)commands[2] * 10)));
        }

        public void Step(int ms = 0, params Touch[] touches)
        {
            Draw(ms, touches);
            Show();
        }

        public void NearGround(bool changeInAir = true)
        {
            Step(100, Touch.Flight);
            Check(Flying && Exhaust > 0, "fresh takeoff");
            if (changeInAir) Step(100, Touch.Language);
            else Step(100);
            for (int i = 0; i < 3; ++i) Step(100);
            Check(Flying && Math.Abs(Y - height * .31f) <= 6.01f && Exhaust > 0, "full lift");
            Step(100, Touch.Flight);
            Check(!Flying && Y < height * .45f && Exhaust > 0, "descent with remaining plume");
            for (int i = 0; i < 3; ++i) Step(100);
            float hover = MathF.Min(width / 1080f, height / 1800f) * 6 * MathF.Sin(clock * 3e-9f);
            float gap = height * .51f + hover - Y;
            Check(Math.Abs(gap - height * .2f * .04f * .04f * 2.92f) < .01f, "still descending");
        }

        public void Denied()
        {
            bool chinese = Chinese;
            Step(100, Touch.Flight);
            Check(!Flying && Chinese == chinese && Math.Abs(Y - height * .51f) <= 6.01f &&
                  Exhaust == 0 && Prompt && Texture(50) == 15 && Find(200) >= 0 &&
                  Math.Abs(Read(50, 2) + Read(50, 0) * .5f - width * .25f) < .01f, "ground switch prompt");
#if !NOVA_PACK_ONLY
            Check(Game.Inspect().Decision is { Target: "flight", Accepted: false, Reason: "ground_switch_required",
                  Request: "", Measure: "launched", Before: 0, After: 0, Feedback: true }, "flight rejection");
#endif
        }

        public object Evidence(string name) => new
        {
            name, width, height, frames = submission, commands = Convert.ToHexStringLower(digest.GetHashAndReset())
        };

        public void Dispose()
        {
            Game.Dispose();
            digest.Dispose();
        }
    }

    private static void Run(Type type, StartInfo info, bool update, int w, int h, List<object> evidence)
    {
        Flight New() => new(type, info, w, h);
        using (var reverse = New())
        {
            reverse.Step(0, Touch.Flight);
            reverse.Step(0, Touch.Flight);
            reverse.NearGround();
            reverse.Step(0, Touch.Flight);
            reverse.Step(100);
            Check(reverse.Flying && reverse.Exhaust > 0 && reverse.Y < h * .5f, "reverse before touchdown");
            evidence.Add(reverse.Evidence("reverse"));
        }

        using var flight = New();
        flight.NearGround();
        flight.Step(0, Touch.Language);
        Check(!flight.Chinese && !flight.Flying, "switch before touchdown");
        flight.Draw(100);
        flight.Show(delayed: update);
        if (update)
        {
            flight.Denied();
            flight.Game.CancelInput();
            flight.Step();
            flight.Denied();
            flight.Draw(0, Touch.Language);
            flight.Show(delayed: true);
            Check(flight.Chinese && !flight.Flying && !flight.Prompt, "confirmed switch, no replay");
            flight.Step(100);
            Check(!flight.Flying && flight.Chinese, "no deferred launch");
        }
        flight.Step(100, Touch.Flight);
        Check(flight.Flying && !flight.Prompt && flight.Exhaust > 0, "direct ascent or fresh unlocked click");
        flight.Step(100, Touch.Flight);
        flight.Step(100, Touch.Flight);
        Check(flight.Flying && !flight.Prompt, "no second lock");
        evidence.Add(flight.Evidence("arrival"));
        if (!update) return;

        // A switch in the very update which reaches zero is still in descent.
        using var edge = New();
        edge.NearGround();
        edge.Step(100, Touch.Language);
        Check(!edge.Chinese && !edge.Flying, "accepted the last descent switch");
        edge.Denied();
        edge.Step(0, Touch.Flight, Touch.Language);
        Check(edge.Chinese && !edge.Flying && !edge.Prompt, "no replay of an earlier rejected launch");
        edge.Step(100, Touch.Flight);
        Check(edge.Flying && edge.Exhaust > 0, "fresh click after switch");
        evidence.Add(edge.Evidence("landing-frame"));

        // English keeps exactly the same visible buttons across touchdown.
        using var old = New();
        old.NearGround(changeInAir: false);
        old.Step(100, Touch.PressLanguage);
        old.Step(0, Touch.ReleaseLanguage);
        Check(!old.Chinese, "press in descent must not count");
        old.Denied();
        old.Draw(0, Touch.Language);

        using var current = New();
        current.NearGround();
        current.Step(100);
        old.Show();
        old.Game.Dispose();
        Reject(() => old.Game.Presented(999), "stale display on disposed instance");
        current.Denied();
        current.Step(0, Touch.Language, Touch.Flight);
        Check(!current.Flying && !current.Chinese && !current.Prompt, "no launch before switch is shown");
        current.Step(100, Touch.Flight);
        Check(current.Flying && current.Exhaust > 0, "new click after displayed switch");
        evidence.Add(old.Evidence("late"));
        evidence.Add(current.Evidence("restart"));
    }

    public static int Main(string[] args)
    {
        try
        {
            var type = Assembly.LoadFrom(args[1]).GetType("Project.Game", true)!;
            var config = JsonSerializer.Deserialize<JsonElement>(File.ReadAllBytes(Path.Combine(args[0], "application.json")));
            string? Field(string name) => config.GetProperty(name).GetString();
            var start = new StartInfo(Path.Combine(args[0], Field("content")!), Field("contentPin"), Field("buildId"), "");
            var evidence = new List<object>();
            foreach (var (w, h) in new[] { (1080, 1800), (1080, 2400), (720, 1600), (768, 1024), (393, 853) })
                Run(type, start, args[2] == "B", w, h, evidence);
            Console.WriteLine(JsonSerializer.Serialize(new { ok = true, evidence }));
            return 0;
        }
        catch (Exception error)
        {
            Console.Error.WriteLine(error);
            return 2;
        }
    }
}
