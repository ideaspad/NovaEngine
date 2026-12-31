using System;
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

// Private development entry point. One window, one sequential request at a time.
public static unsafe class Game
{
    [DllImport("nova_web_bridge", CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaPreviewBind(uint version,
        delegate* unmanaged[Cdecl]<uint, uint, ulong, ulong, ulong, ulong, ulong*, uint> hook);

    [DllImport("nova_web_bridge", CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaPreviewStage(byte* png, uint size, uint x, uint y, uint width, uint height);

    private static Session? current;
    private static readonly JsonSerializerOptions Options = new(JsonSerializerDefaults.Web);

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
            var session = new Session(
                Environment.GetEnvironmentVariable("NOVA_PREVIEW_SESSION") ?? throw new InvalidOperationException(),
                Environment.GetEnvironmentVariable("NOVA_PREVIEW_ROOT") ?? throw new InvalidOperationException());
            uint result = GameHost.Bind(bind, output, () => session);
            if (result != 0) return result;
            current = session;
            return NovaPreviewBind(1, &Hook);
        }
        catch (Exception e) { Console.Error.WriteLine(e); return 1; }
    }

    private enum Verb : uint { Open = 1, Tick, Reload, Down, Up, FailUpload, FailPresent, Stale }
    private readonly record struct Request(Verb Command, ulong Seq, ulong Frame, ulong InputFrame, ulong InputLayout);

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Hook(uint phase, uint verb, ulong seq, ulong frame,
                             ulong previousFrame, ulong previousLayout, ulong* layout)
    {
        try
        {
            if (current == null || layout == null) return 1;
            *layout = current.Advance(phase, new((Verb)verb, seq, frame, previousFrame, previousLayout), *layout);
            return 0;
        }
        catch (Exception e) { Console.Error.WriteLine(e); return 1; }
    }

    private sealed class View
    {
        internal readonly CardGame Game;
        internal readonly PreviewBurst[] Pools = new PreviewBurst[2];

        internal View(PreviewSnapshot snapshot, View? previous)
        {
            Game = new(snapshot, previous?.Game);
            for (int i = 0; i < Game.Cards.Length; i++)
            {
                var card = Game.Cards[i];
                // A collapsed control is valid UI. This four-sprite fixture
                // needs a measurable panel for each instrumented sword.
                // Reject before staging, not in the positive-area Submit.
                var bounds = card.Button.Bounds;
                if (bounds.Width == 0 || bounds.Height == 0)
                {
                    var field = bounds.Width == 0 ? "width" : "height";
                    var file = snapshot.Graph.Identities.Paths[CardGame.PanelRoot];
                    var fault = new AssetFault("empty_preview_control", file, $"/children/{i}/layout/{field}");
                    fault.Data["chain"] = new[] { CardGame.PanelRoot };
                    throw SourceJson.Locate(fault, snapshot.Files);
                }
                int prior = previous == null ? -1 :
                    Array.FindIndex(previous.Game.Cards, p => ReferenceEquals(p, card));
                Pools[i] = prior >= 0 ? previous!.Pools[prior] : new PreviewBurst(card);
            }

            // Both cards use slot zero. A different image cannot replace the
            // texture of the still-live left card under a right-only request.
            var image = Game.Cards[1].Image;
            var first = Game.Cards[0].Image;
            if (first.Digest != image.Digest || !first.Rect.SequenceEqual(image.Rect))
                throw new AssetFault("shared_slot_conflict", image.File);
            var png = snapshot.Read(image.File);
            var rect = image.Rect;
            fixed (byte* ptr = png.Span)
                if (NovaPreviewStage(ptr, (uint)png.Length, (uint)rect[0], (uint)rect[1],
                                     (uint)rect[2], (uint)rect[3]) != 0)
                    throw new AssetFault("upload_failed", image.File);
        }
    }

    private sealed class Session(string session, string root) : Game2D
    {
        private readonly PreviewLoader loader = new(root);
        private View? active, candidate;
        private ulong displayed;
        private Request request;
        private uint step;
        private bool loading;
        private string[] earlierReads = [];
        private object? error;
        private View Drawing => candidate ?? active ?? throw new InvalidOperationException();

        public override void Update(ref GameFrame frame)
        {
            if (step != 2) throw new InvalidOperationException();
            (active ?? Drawing).Game.Input(ref frame);
            Drawing.Game.Paint(ref frame);
            step = 3;
        }

        internal ulong Advance(uint phase, Request next, ulong layout)
        {
            if (phase == 1)
            {
                if (step != 0 || next.Seq != request.Seq + 1 || next.InputLayout != layout ||
                    layout != (active?.Game.Generation ?? 0) || next.InputFrame != displayed ||
                    (next.Command == Verb.Open) != (active == null))
                    throw new InvalidOperationException("Stale preview owner");
                request = next;
                error = null;
                earlierReads = [];
                loading = next.Command is Verb.Open or Verb.Reload or Verb.FailUpload or Verb.FailPresent or Verb.Stale;
                step = 1;
                if (loading)
                {
                    try { candidate = new View(Capture(), active); }
                    catch (AssetFault fault) { Reject(fault); }
                }
                return Drawing.Game.Generation;
            }
            if (request != next || layout != Drawing.Game.Generation)
                throw new InvalidOperationException("Mismatched callback");
            if (phase == 2 && step == 1)
            {
                step = 2;
                if (candidate != null)
                {
                    try
                    {
                        if (request.Command == Verb.Stale)
                        {
                            // Real supersession on this SourceStore. Neither
                            // the late result nor the abandoned request wins.
                            earlierReads = loader.Reads;
                            _ = Capture();
                        }
                        loader.Verify(candidate.Game.Source);
                    }
                    catch (AssetFault fault) { Reject(fault); }
                }
                return Drawing.Game.Generation;
            }
            if (phase is not (3 or 4) || step != 3) throw new InvalidOperationException("Missing frame");
            step = 0;
            return Complete(phase == 3);
        }

        private PreviewSnapshot Capture() => active == null ? loader.Prepare() :
            loader.Prepare(active.Game.Source, CardGame.PanelRoot, CardGame.SceneRoot);

        private void Reject(AssetFault fault)
        {
            candidate = null;
            error = new { fault.Code, fault.File, fault.Path, fault.Offset, chain = fault.Data["chain"] };
            if (active == null)
            {
                Send("RF_ERROR", new { session, request.Seq, request.Frame, error, reads = loader.Reads });
                throw new InvalidOperationException("Initial preview unavailable", fault);
            }
        }

        private ulong Complete(bool presented)
        {
            var drawn = Drawing.Game;
            bool published = candidate != null && presented;
            if (!presented) Reject(new AssetFault("present_failed", drawn.Cards[1].Image.File));
            else
            {
                if (candidate != null)
                {
                    if (active != null) drawn.CommitRight();
                    active = candidate;
                    candidate = null;
                }
                displayed = request.Frame;
            }
            var current = active ?? throw new InvalidOperationException();
            var game = current.Game;
            var bursts = game.Cards.Select((card, i) =>
                current.Pools[i].Step(card.Generation, request.Seq, card.Button.Id == game.Clicked)).ToArray();
            Send("RF_GAME", new
            {
                session, request.Seq, request.Frame, request.InputFrame, request.InputLayout,
                drawLayout = drawn.Generation, layout = game.Generation, published, error,
                game.Clicks, game.Clicked, game.Consumed, game.Hit, bursts,
                sourceDigest = game.Source.Digest, draws = drawn.Draws.Select(Describe),
                instances = game.Draws.Select(Describe),
                reads = loading ? earlierReads.Concat(loader.Reads).ToArray() : Array.Empty<string>()
            });
            return game.Generation;
        }

        private static object Describe(CardDraw draw, int order)
        {
            Card card = draw.Owner;
            UiRect r = draw.Bounds;
            var value = draw.IsSword ? card.SwordOpacity : card.PanelOpacity;
            string view = draw.IsSword ? "Scene" : "UI";
            return new
            {
                draw.Tag, order, view, instance = view + "/" + value.Placements[0],
                card.Generation, sourceDigest = card.Source.Digest,
                rootGuid = value.Chain[0], value.Placements, node = "9", component = "11",
                value.TypeGuid, value.StableId, authored = value.Value,
                runtime = (draw.IsSword ? card.Sword : card.Panel).Opacity, dynamic = false,
                value.Layer, value.File, value.Path, value.Chain,
                textureGuid = card.Image.Guid, slice = card.Image.LocalId, card.Image.Digest,
                rect = new[] { r.X, r.Y, r.Width, r.Height }, draw.Color
            };
        }
    }
}
