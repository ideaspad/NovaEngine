#nullable enable

using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Nodes;
using Nova.Application;
using Nova.Gameplay;
using Nova.Language;

internal static class Program
{
    private const ulong Tenth = 100_000_000;
    private const uint Format = 0x4e470002;
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);

    private static void Check(bool condition, string reason)
    {
        if (!condition) throw new InvalidDataException(reason);
    }

    private static bool Near(float a, float b) => MathF.Abs(a - b) < .01f;

    private static void MustReject(Action operation, string reason)
    {
        try { operation(); }
        catch (InvalidOperationException) { return; }
        throw new InvalidDataException("Expected rejection: " + reason);
    }

    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame Borrow(Session session, ulong now, ulong dt,
                                           ReadOnlySpan<uint> input, Span<uint> commands);

    // Both classes come from the unmodified project build. Compare complete
    // command buffers under the original unpressed skin, with no editor reload.
    private static object CompareOriginal(Type type, StartInfo start, int width, int height)
    {
        const int seed = 20270101, frames = 4096;
        var originalType = type.Assembly.GetType("Desktop.Port", throwOnError: true)!;
        var original = (Game2D)Activator.CreateInstance(originalType, nonPublic: true)!;
        using var current = (IApplication)Activator.CreateInstance(type)!;
        current.Start(start);
        var random = new Random(seed);
        var input = new uint[17];
        var oldRows = new uint[3 + 10 * GameFrame.MaxSprites];
        var newRows = new uint[oldRows.Length];
        using var stream = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
        int quads = 0, flightPresses = 0, languagePresses = 0;
        ulong clock = 0;
        for (int i = 0; i < frames; ++i)
        {
            Array.Clear(input);
            Array.Clear(oldRows);
            Array.Clear(newRows);
            input[0] = oldRows[0] = newRows[0] = Format;
            input[1] = (uint)width;
            input[2] = (uint)height;
            int action = i == 0 ? 0 : random.Next(12);
            ulong elapsed = i % 7 == 0 ? 0 : (ulong)random.Next(1, 220_000_001);
            if (action is >= 1 and <= 4)
            {
                if (action == 1) ++languagePresses;
                if (action == 2) ++flightPresses;
                int x = action switch { 1 => width / 4, 2 => width * 3 / 4, 3 => width / 2, _ => width + 1 };
                input[4] = 2;
                input[9] = 256u | (uint)EdgeKind.Capture;
                input[13] = 256u | (uint)EdgeKind.Uncapture;
                input[10] = input[14] = 1;
                input[11] = input[15] = (uint)x;
                input[12] = input[16] = (uint)(height * .85f);
            }
            clock += elapsed;
            var a = Borrow(default, clock, elapsed, input, oldRows);
            var b = Borrow(default, clock, elapsed, input, newRows);
            original.Update(ref a);
            current.Update(ref b);
            current.Presented((ulong)i + 1);
            var submitted = oldRows.AsSpan(0, 3 + 10 * a.SpriteCount);
            if (!submitted.SequenceEqual(newRows.AsSpan(0, 3 + 10 * b.SpriteCount)))
                throw new InvalidDataException($"First original-game difference at {width}x{height}, frame {i + 1}.");
            quads += a.SpriteCount;
            stream.AppendData(MemoryMarshal.AsBytes(submitted));
        }
        Check(flightPresses == 354 && languagePresses == 364, "unexpected input schedule");
        return new { width, height, frames, seed, flightPresses, languagePresses, quads,
                     sha256 = Convert.ToHexStringLower(stream.GetHashAndReset()) };
    }

    private readonly record struct Sprite(float X, float Y, float W, float H, uint Rgba, uint Tag, uint Slot);
    private sealed class Playfield : IDisposable
    {
        private readonly uint[] buffer = new uint[3 + 10 * GameFrame.MaxSprites];
        private readonly IncrementalHash stream = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
        private readonly int width, height;
        private readonly float scale;
        private readonly int left, right, y;
        private readonly IApplication game;
        private ulong time, sequence;
        private Sprite[] sprites = [];
        private Sprite Get(uint tag) => sprites.Single(item => item.Tag == tag);
        private int Plume => sprites.Count(item => item.Slot == 6);
        private float CenterY => Get(4).Y + Get(4).H * .5f;

#if !NOVA_PACK_ONLY
        private JsonElement State => JsonSerializer.SerializeToElement(game.Inspect().State, Json);
        private float Height => State.GetProperty("height").GetSingle();
#endif
        internal Playfield(Type type, StartInfo start, int w, int h)
        {
            game = (IApplication)Activator.CreateInstance(type)!;
            game.Start(start);
            MustReject(() => game.Start(start), "double start");
            (width, height, left, right, y) = (w, h, w / 4, w * 3 / 4, (int)(h * .85f));
            scale = MathF.Min(w / 1080f, h / 1800f);
#if !NOVA_PACK_ONLY
            MustReject(() => game.Inspect(), "read before display");
#endif
            Step();
            Labels(false, false);
        }

        private void Step(ulong elapsed = 0, int x = -1, string kind = "", bool positioned = true)
        {
            Span<uint> input = stackalloc uint[17];
            input.Clear();
            input[0] = Format;
            input[1] = (uint)width;
            input[2] = (uint)height;
            input[4] = kind switch
            {
                "" or "held" => 0u,
                "tap" => 2u,
                "down" or "up" => 1u,
                _ => throw new ArgumentException(kind)
            };
            if (kind == "down" || kind == "held") input[7] = 2;
            for (int i = 0; i < input[4]; ++i)
            {
                int offset = 9 + i * 4;
                input[offset] = (positioned ? 256u : 0) | (kind == "up" || i == 1 ? 3u : 2u);
                input[offset + 1] = 1;
                input[offset + 2] = unchecked((uint)x);
                input[offset + 3] = (uint)y;
            }
            Array.Clear(buffer);
            buffer[0] = Format;
            time += elapsed;
            var frame = Borrow(default, time, elapsed, input, buffer);
            game.Update(ref frame);
#if !NOVA_PACK_ONLY
            MustReject(() => game.Inspect(), "unconfirmed frame");
#endif
            game.Presented(++sequence);
            stream.AppendData(MemoryMarshal.AsBytes(buffer.AsSpan(0, 3 + 10 * frame.SpriteCount)));
            sprites = new Sprite[frame.SpriteCount];
            float F(int word) => BitConverter.UInt32BitsToSingle(buffer[word]);
            for (int i = 0; i < sprites.Length; ++i)
            {
                int p = 3 + 10 * i;
                sprites[i] = new Sprite(F(p + 2), F(p + 5), F(p), F(p + 4), buffer[p + 6], buffer[p + 7],
                                        buffer[p + 8]);
                Check(F(p) > 0 && F(p + 4) > 0 && F(p + 1) == 0 && F(p + 3) == 0, "sprite geometry");
            }
            Check(Plume <= 48 && sprites.Length <= 128, "sprite capacity");
            Check(sprites.Take(3).Select(s => s.Slot).SequenceEqual(new uint[] {1,2,3}) &&
                  sprites.Skip(3).Take(Plume).All(s => s.Slot == 6) &&
                  sprites[3 + Plume].Slot == 5 && sprites[4 + Plume].Slot == 4, "draw order");
#if !NOVA_PACK_ONLY
            var view = game.Inspect();
            var state = State;
            Check(view.Load > 0 && view.World > 0 && state.GetProperty("presentedSubmission").GetUInt64() == sequence,
                  "observation not bound to submission");
            foreach (var target in view.Targets)
            {
                var piece = Get(target.Id == "language" ? 9u : 11u);
                Check(target.Id == target.Action && target.Generation > 0 &&
                      Near(piece.X, target.X) && Near(piece.Y, target.Y) && Near(piece.W, target.Width) &&
                      Near(piece.H, target.Height), "observed hit rectangle differs from drawing");
            }
            Check(view.Targets.Length == 2 && view.Targets[0].Source == null && view.Targets[1].Source != null,
                  "missing or invented target source");
            Check(Near(state.GetProperty("rocketY").GetSingle(), CenterY) &&
                  state.GetProperty("plume").GetProperty("live").GetInt32() == Plume, "observed result");
            if (view.Decision is { } d)
                Check(d.Accepted == !string.IsNullOrEmpty(d.Request) && d.Target == d.Action &&
                      state.GetProperty("measures").GetProperty(d.Measure).GetInt64() == d.After &&
                      d.Accepted == (d.Before != d.After), "business decision");
#endif
        }

        private void Tap(int x, ulong dt = 0) => Step(dt, x, "tap");

        private void Labels(bool chinese, bool flying, float rightWidth = 378)
        {
            Check(Get(7).Slot == (chinese ? 8u : 7u) && Get(9).Slot == (chinese ? 10u : 9u) &&
                  Get(11).Slot == (chinese ? 13u : 11u) + (flying ? 1u : 0u), "wrong title or buttons");
            foreach (var tag in new uint[] { 9, 11 })
            {
                var box = Get(tag);
                Check(Near(box.X + box.W / 2, width * (tag == 9 ? .25f : .75f)) &&
                      Near(box.Y + box.H / 2, height * .85f) && Near(box.H, 152 * scale) &&
                      Near(box.W, (tag == 9 ? 378 : rightWidth) * scale), "control geometry");
            }
#if !NOVA_PACK_ONLY
            Check(State.GetProperty("chinese").GetBoolean() == chinese &&
                  State.GetProperty("launched").GetBoolean() == flying, "wrong reported language or flight");
#endif
        }

        internal object Run(Type type, StartInfo start)
        {
            // Cross-control drag, lost capture, missing coordinates and the button gap.
            Step(0, left, "down");
            Step(0, right, "up");
            Step(0, right, "down");
            Step();
            Step(0, right, "up");
            Step(0, right, "tap", false);
            Tap(width / 2);
            Labels(false, false);
            Tap(left);
            Labels(true, false);
            Tap(right);
            int minLeft = int.MaxValue, minRight = int.MaxValue;
            for (int i = 0; i < 240; ++i)
            {
                Step(i % 3 == 2 ? 8_333_334UL : 8_333_333UL);
                if (i < 120) continue;
                Check(MathF.Abs(CenterY - .31f * height) <= 6.01f * scale, "flight altitude");
                int a = 0, b = 0;
                foreach (var p in sprites.Where(item => item.Slot == 6 && (item.Rgba & 255) >= 64))
                {
                    float dx = (p.X + p.W * .5f - width / 2f) / scale;
                    Check(p.Y > Get(5).Y, "spark above nozzle");
                    if (dx < -14) ++a;
                    if (dx > 14) ++b;
                }
                minLeft = Math.Min(minLeft, a);
                minRight = Math.Min(minRight, b);
            }
            Check(minLeft >= 3 && minRight >= 3, "missing bilateral plume");
            Labels(true, true);
            using var other = new Playfield(type, start, width, height);
            Check(other.Plume == 0, "reused exhaust");
#if !NOVA_PACK_ONLY
            Check(other.game.Inspect().World != game.Inspect().World, "reused instance");
            var plume = State.GetProperty("plume");
            Check(plume.GetProperty("emitted").GetUInt64() == 184 && plume.GetProperty("dropped").GetUInt64() == 0,
                  "wrong integrated particle clock");
#endif

            // An old release after focus loss must not land a new or resumed flight.
            Step(0, right, "down");
            game.CancelInput();
            float heldY = CenterY;
            int heldParticles = Plume;
            Step();
            Step(0, right, "up");
            Check(CenterY == heldY && Plume == heldParticles, "resume tick repeated");
            Labels(true, true);
            Tap(left);
            Labels(false, true);
            Tap(right, Tenth);
            Labels(false, false);
            for (int i = 1; i < 4; ++i) Step(Tenth);
            Tap(left);
            Labels(true, false);
#if !NOVA_PACK_ONLY
            Check(MathF.Abs(Height - .04f) < .00001f && !State.GetProperty("grounded").GetBoolean(),
                  "last descent mistaken for landing");
#endif
            Step(Tenth);
            Check(Plume == 0 && MathF.Abs(CenterY - .51f * height) < 6.01f * scale, "did not settle");
#if !NOVA_PACK_ONLY
            Check(Height == 0 && State.GetProperty("grounded").GetBoolean() &&
                  State.GetProperty("lastLanding").GetUInt64() == sequence, "wrong first grounded frame");
#endif
            Tap(right, Tenth);
            Labels(true, true);
            Check(CenterY < .49f * height && Plume > 0, "direct relaunch did not move");
            Tap(right);
            Labels(true, false);
            Step(50_000_000);
            Tap(right, Tenth);
            Labels(true, true);
            for (int i = 0; i < 5; ++i) Step(Tenth);
            Tap(right, Tenth);
            for (int i = 1; i < 4; ++i) Step(Tenth);
            Tap(right); // reverse at 400 ms with no added time
            Labels(true, true);
            Step(Tenth);
            Check(CenterY < .48f * height && Plume > 0, "descent reversal failed");
            other.Step(0, right, "up");
            other.Labels(false, false);
            Check(other.Plume == 0, "second session changed");
            other.Tap(right, 3_000_000_000);
#if !NOVA_PACK_ONLY
            Check(MathF.Abs(other.Height - .3f) < .00001f, "125ms cap");
#endif
            Check(other.Plume == 11, "unclamped emission");
            return new { width, height, frames = sequence + other.sequence, minLeft, minRight,
                         first = Convert.ToHexStringLower(stream.GetHashAndReset()),
                         second = Convert.ToHexStringLower(other.stream.GetHashAndReset()) };
        }

#if !NOVA_PACK_ONLY
        internal object Feedback()
        {
            // A full pool must not crowd the prompt out of the fixed sprite budget.
            Tap(right);
            for (int i = 0; i < 4; ++i) Step(125_000_000);
            Step(55_000_000);
            var plume = State.GetProperty("plume");
            Check(Plume == 48 && plume.GetProperty("requested").GetUInt64() == 51 &&
                  plume.GetProperty("dropped").GetUInt64() == 3, "full plume accounting");
            int peak = 0;
            foreach (var chinese in new[] { false, true })
            {
                foreach (int x in new[] { left, right })
                {
                    Step(0, x, "down");
                    game.Reload();
                    Step(0, x, "up");
                    var d = game.Inspect().Decision;
                    Check(d is { Accepted: false, Request: "", Feedback: true, Reason: "binding_changed" } &&
                          d.Target == (x == left ? "language" : "flight"), "rejection lacks evidence");
                    Check(Plume == 48 && Near(Get(50).X + Get(50).W * .5f, x) &&
                          Get(52).Y + Get(52).H < Get(x == left ? 9u : 11u).Y, "misplaced prompt");
                    Check(sprites.Count(s => s.Tag >= 200) > 20, "missing localized lettering");
                    Labels(chinese, true);
                    peak = Math.Max(peak, sprites.Length);
                }
                Tap(left);
                Labels(!chinese, true);
                Check(!sprites.Any(s => s.Tag == 50), "prompt persisted on recovery");
            }
            // Reload and present while pressed. A later release can no longer
            // reach the game, unlike the same-frame stale release above.
            Step(0, right, "down");
            game.Reload();
            Step(kind: "held");
            Step(0, right, "up");
            Labels(false, true);
            Check(game.Inspect().Decision == null, "expired capture was dispatched");
            Tap(right);
            Labels(false, false);
            return new { peak, frames = sequence, fullPool = 48, dropped = 3, rejectionCases = 4 };
        }

        internal object Edits(string directory)
        {
            var file = Path.Combine(directory, "Assets", "port.json");
            byte[] original = File.ReadAllBytes(file);
            var root = JsonNode.Parse(original)!;
            var records = root["children"]!.AsArray();
            var local = records.Single(o => (string?)o!["localId"] == "18")!;
            var fields = local["overrides"]!.AsArray();
            var button = fields.Single(o => (string?)o!["field"] == "width")!;
            var state = fields.Single(o => (string?)o!["field"] == "state")!;
            void Write() => File.WriteAllBytes(file, JsonSerializer.SerializeToUtf8Bytes(root, Json));

            Tap(left);
            Labels(true, false);
            var address = JsonSerializer.SerializeToElement(game.Inspect().Targets[1].Source, Json);
            Check(address.GetProperty("address").GetProperty("placements")[0].GetString() == "18",
                  "wrong placement");
            string? revision = State.GetProperty("revision").GetString();
            Tap(1010);
            Labels(true, false);
            try
            {
                bool touched = false;
                foreach (int invalid in new[] { 0, 541 })
                {
                    button["value"] = invalid;
                    Write();
                    try { game.Reload(() => touched = true); throw new InvalidDataException("Bad source accepted"); }
                    catch (Nova.Assets.AssetFault) { }
                    Check(!touched, "bad controls published images");
                    Step();
                    Check(State.GetProperty("revision").GetString() == revision, "bad revision published");
                }
                button["value"] = 420;
                state["value"] = 2;
                Write();
                MustReject(() => game.Reload(), "duplicate role");
                state["value"] = 1;
                records.Remove(local);
                records.Insert(0, local);
                Write();
                try
                {
                    game.Reload(() => throw new IOException("image decoder refused the new PNG"));
                    throw new InvalidDataException("Invalid image did not veto reload");
                }
                catch (IOException error) when (error.Message.StartsWith("image decoder", StringComparison.Ordinal)) { }
                Step();
                Check(State.GetProperty("revision").GetString() == revision, "image failure changed source");
                Labels(true, false);

                Step(0, right, "down");
                game.Reload(() => touched = true);
                Step(0, right, "up");
                Check(touched && game.Inspect().Decision is { Accepted: false, Reason: "binding_changed" } &&
                      Get(50).Slot == 15 && Height == 0, "stale click crossed reload");
                string? next = State.GetProperty("revision").GetString();
                Check(next != revision && State.GetProperty("active").GetProperty("placement").GetString() == "18",
                      "edited revision not shown");
                Labels(true, false, 420);
                Tap(1020);
                Labels(true, false, 420);
                Tap(1010, Tenth);
                Labels(true, true);
                Check(Height > 0 && game.Inspect().Decision is { Accepted:true, Target:"flight" }, "new hit");
                Tap(right);
                Labels(true, false); // descending still uses shared binding
                Step(Tenth);
                Labels(true, false, 420);
                Tap(left);
                Labels(false, false);
                Tap(1010);
                Labels(false, false);
                Tap(left);
                int[] widths = [1, 2, 3, 378, 420, 540];
                foreach (var width in widths)
                {
                    button["value"] = width;
                    Write();
                    game.Reload();
                    Step();
                    int first = right - width / 2;
                    int outside = right + (width + 1) / 2;
                    Tap(first - 1);
                    Tap(outside);
                    Labels(true, false, width);
                    Tap(first, Tenth);
                    Labels(true, true);
                    Tap(right, Tenth);
                    Labels(true, false, width);
                    Tap(outside - 1, Tenth);
                    Labels(true, true);
                    Tap(right, Tenth);
                    Labels(true, false, width);
                }
                File.WriteAllBytes(file, original);
                game.Reload();
                Step();
                Tap(1010);
                Labels(true, false);
                Check(State.GetProperty("revision").GetString() == revision, "undo revision");
                Tap(right, Tenth);
                Labels(true, true);
                return new { frames = sequence, revision, next, widths, restored = true };
            }
            finally { File.WriteAllBytes(file, original); }
        }
#endif
        public void Dispose()
        {
            game.Dispose();
            game.Dispose();
            stream.Dispose();
            MustReject(() => game.Presented(sequence), "stale receipt");
        }
    }

    private static void Run(string[] args)
    {
        Type type = Assembly.LoadFrom(Path.GetFullPath("Game.Business.dll")).GetType(args[0], true)!;
        Check(type.Assembly != typeof(IApplication).Assembly && typeof(IApplication).IsAssignableFrom(type),
              "bad module entry");
        var metadata = type.Assembly.GetCustomAttributes<AssemblyMetadataAttribute>().ToDictionary(a => a.Key);
        var pin = Convert.ToHexStringLower(SHA256.HashData(File.ReadAllBytes(typeof(IApplication).Assembly.Location)));
        Check(metadata["Nova.Profile"].Value == (args.Length == 2 ? "preview" : "pack") &&
              metadata["Nova.Project"].Value == "starport" && metadata["Nova.HostPin"].Value == pin,
              "unexpected business metadata");
        var start = new StartInfo(args[1], args.Length > 2 ? args[2] : null, args.Length > 3 ? args[3] : null, "");
        var common = new List<object>();
        var parity = new List<object>();
        foreach (var (w,h) in new[] { (1080,1800), (1080,2400), (720,1600), (768,1024), (393,853) })
        {
            using var game = new Playfield(type, start, w, h);
            common.Add(game.Run(type, start));
            parity.Add(CompareOriginal(type, start, w, h));
        }
#if NOVA_PACK_ONLY
        Check(type.GetMethod("Reload") == null && type.GetMethod("Inspect") == null, "leaked developer entry");
        Console.WriteLine(JsonSerializer.Serialize(new { common, parity, noInspection = true }, Json));
#else
        using var notice = new Playfield(type, start, 1080, 1800);
        using var editable = new Playfield(type, start, 1080, 1800);
        var result = new { common, parity, feedback = notice.Feedback(), edits = editable.Edits(args[1]) };
        Console.WriteLine(JsonSerializer.Serialize(result, Json));
#endif
    }

    public static int Main(string[] args)
    {
        CultureInfo.CurrentCulture = CultureInfo.InvariantCulture;
        try { Run(args); return 0; }
        catch (Exception error) { Console.Error.WriteLine(error); return 2; }
    }
}
