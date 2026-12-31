using System;
using System.IO;
using System.Linq;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using Nova.Assets;
using Nova.Gameplay;
using Nova.Language;
using PreviewSample;

namespace Desktop;

// Fixed experiment. The native clock owns the seven boundaries. No commands,
// paths, or replacement data are accepted from a running editor.
public static unsafe class Game
{
    [DllImport("nova_web_bridge", CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaPackBind(delegate* unmanaged[Cdecl]<ulong, uint> begin);

    [DllImport("nova_web_bridge", CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaPackImage(byte* image, uint size, uint x, uint y, uint width, uint height);

    private static readonly string[] Slots = ["A", "missing", "mixed", "corrupt", "incompatible", "B", "A"];
    private static readonly JsonSerializerOptions Options = new(JsonSerializerDefaults.Web);
    private static Playback? player;

    private static string Required(string key) =>
        Environment.GetEnvironmentVariable(key) ?? throw new InvalidOperationException(key);

    private static void Send(string kind, object record)
    {
        Console.WriteLine(kind + " " + JsonSerializer.Serialize(record, Options));
        Console.Out.Flush();
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint Enter(nint bind, NovaLangGame* output)
    {
        try
        {
            Console.OutputEncoding = new UTF8Encoding(false, true);
            var game = new Playback(Required("NOVA_FIXTURE_SESSION"));
            uint status = GameHost.Bind(bind, output, () => game);
            if (status != 0) return status;
            player = game;
            return NovaPackBind(&Begin);
        }
        catch (Exception error) { Console.Error.WriteLine(error); return 1; }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Begin(ulong frame)
    {
        try { return player?.Begin(frame) ?? 2; }
        catch (Exception error) { Console.Error.WriteLine(error); return 2; }
    }

    private sealed class Instance
    {
        internal readonly CardGame Cards;
        internal readonly PreviewBurst[] Pools;

        internal Instance(PreviewSnapshot source)
        {
            Cards = new(source);
            Pools = Cards.Cards.Select(card => new PreviewBurst(card)).ToArray();
        }
    }

    private sealed class Playback(string session) : Game2D
    {
        private PreviewSnapshot? definitions;
        private Instance? active;
        private ulong previousFrame, layout, inputLayout;
        private int segment = -1;
        private bool published;
        private string version = "";
        private object? error, startup, transition;
        private string[] reads = [];

        internal uint Begin(ulong frame)
        {
            if (frame != previousFrame + 1 || frame != 1 + 13UL * (ulong)(segment + 1) ||
                ++segment >= Slots.Length) throw new InvalidOperationException("Unexpected frame");
            string candidate = Slots[segment];
            var directory = Path.Combine(Environment.CurrentDirectory, "data", candidate);
            var oldDefinitions = definitions;
#if NOVA_PACK_ONLY
            PackReader? reader = null;
#else
            // Only the package run attempts the four bad releases. Consume
            // exactly the same input against the retained game in both runs.
            if (candidate is not ("A" or "B")) return 0;
            var loader = new PreviewLoader(directory);
#endif
            try
            {
#if NOVA_PACK_ONLY
                string pin = Required(candidate switch
                {
                    "A" => "NOVA_FIXTURE_A",
                    "incompatible" => "NOVA_FIXTURE_INVALID",
                    _ => "NOVA_FIXTURE_B"
                });
                reader = PackReader.Open(directory, pin, FixtureId.Build);
                var first = PreviewLoader.Decode(reader.Startup());
                reader.CheckGraph(first);
                startup = new
                {
                    assets = first.Assets.Keys.Order(StringComparer.Ordinal).ToArray(),
                    opacity = first.Resolve(CardGame.PanelRoot, ["17", "4"], "9", "11", "opacity").Runtime
                };
                var files = reader.Complete();
                var graph = PreviewLoader.Decode(files);
                reader.CheckGraph(graph);
                var snapshot = new PreviewSnapshot(files, graph);
#else
                var snapshot = loader.Prepare();
#endif
                // Install definitions first and sample the existing game
                // again before explicitly creating a new one.
                var before = active == null ? null : State(active.Cards);
                definitions = snapshot;
                var retained = active == null ? null : State(active.Cards);
                var next = new Instance(definitions);
#if NOVA_PACK_ONLY
                reader.Verify();
                reads = reader.Reads.ToArray();
#else
                loader.Verify(snapshot);
                reads = loader.Reads;
#endif
                var image = next.Cards.Cards[0].Image;
                var png = definitions.Read(image.File);
                var rect = image.Rect;
                fixed (byte* raw = png.Span)
                    if (NovaPackImage(raw, (uint)png.Length, (uint)rect[0], (uint)rect[1],
                                      (uint)rect[2], (uint)rect[3]) != 0)
                        throw new AssetFault("upload_failed", image.File);
                if (active != null)
                    transition = new { before, retained, created = State(next.Cards) };
                active = next;
                version = candidate;
                published = true;
                layout++;
                return 1;
            }
            catch (AssetFault fault)
            {
                definitions = oldDefinitions;
#if NOVA_PACK_ONLY
                reads = reader?.Reads.ToArray() ?? fault.Data["reads"] as string[] ?? [];
#else
                reads = loader.Reads;
#endif
                error = new { fault.Code, fault.File, fault.Path, fault.Offset, chain = fault.Data["chain"] };
                if (active != null) return 0;
                Send("RF_ERROR", new { session, seq = frame, frame, candidate, error, reads, startup });
                return 2;
            }
        }

        public override void Update(ref GameFrame frame)
        {
            ulong id = frame.Session.Scope.frameId;
            if (active == null || id != previousFrame + 1 || (int)((id - 1) / 13) != segment)
                throw new InvalidOperationException("Mismatched frame");
            var game = active.Cards;
            game.Input(ref frame);
            var bursts = new object[game.Cards.Length];
            for (int i = 0; i < bursts.Length; i++)
            {
                var card = game.Cards[i];
                bursts[i] = active.Pools[i].Step(card.Generation, id, game.Clicked == card.Button.Id);
            }
            game.Paint(ref frame);
            int[] drawn = [active.Pools[0].Draw(ref frame, 2000), active.Pools[1].Draw(ref frame, 3000)];
            Send("RF_GAME", new
            {
                session, seq = id, frame = id, segment, step = (id - 1) % 13,
                inputFrame = previousFrame, inputLayout, layout, published, version,
                candidate = Slots[segment], error, reads, startup,
                game.Hit, game.Clicked, game.Clicks, game.Consumed, bursts, drawn,
                frame.TimeNs, frame.ElapsedNs, snapshot = Describe(game), definitions = transition
            });
            previousFrame = id;
            inputLayout = layout;
            published = false;
            error = startup = transition = null;
            reads = [];
        }

        private static object State(CardGame game) => new
        {
            game.Clicks,
            panel = game.Cards.Select(c => c.Panel.Opacity).ToArray(),
            sword = game.Cards.Select(c => c.Sword.Opacity).ToArray(),
            count = game.Cards.Select(c => c.Count).ToArray()
        };

        private static object Describe(CardGame game)
        {
            var graph = game.Source.Graph;
            return new
            {
                order = graph.Assets.Keys.Order(StringComparer.Ordinal),
                dependencies = graph.Dependencies.ToDictionary(p => p.Key,
                    p => p.Value.Distinct().Order(StringComparer.Ordinal)),
                health = new { game.Health.MaxHp, game.Health.RecoverySpeed },
                scene = graph.Assets[CardGame.SceneRoot].GetProperty("children")
                    .EnumerateArray().Select(node => node.GetProperty("localId").GetString()),
                cards = game.Cards.Select(c => new
                {
                    c.Button.Id, c.Text, c.Action, c.Effect, c.Count,
                    rect = new[] { c.Button.Bounds.X, c.Button.Bounds.Y, c.Button.Bounds.Width, c.Button.Bounds.Height },
                    image = new { c.Image.Guid, c.Image.LocalId, c.Image.Digest, c.Image.Rect },
                    panel = Field(c.PanelOpacity, c.Panel.Opacity),
                    sword = Field(c.SwordOpacity, c.Sword.Opacity)
                })
            };
        }

        private static object Field(EffectiveValue value, float runtime) => new
        {
            rootGuid = value.Chain[0], value.Placements, node = "9", component = "11",
            value.TypeGuid, value.StableId, authored = value.Value, runtime, value.Layer, value.Chain
        };
    }
}
