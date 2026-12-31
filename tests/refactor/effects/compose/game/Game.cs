using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Text.Json.Serialization;
using Nova.Assets;
using Nova.Composition;
using Nova.Effects;
using Nova.Ui;

internal static class Game
{
    private static void Check(bool ok, string detail)
    {
        if (!ok) throw new InvalidDataException(detail);
    }

    private static AssetGraph Load(string mode, string input, string buildId, string revision)
    {
#if NOVA_PACK_ONLY
        Check(mode == "pack", "Expected the delivery profile");
        var reader = PackReader.Open(input, revision, buildId);
        var first = PreviewLoader.Decode(reader.Startup());
        reader.CheckGraph(first);
        var graph = PreviewLoader.Decode(reader.Complete());
        reader.CheckGraph(graph);
        reader.Verify();
        Check(first.Assets.Count == 5 && graph.Assets.Count == 7, "Missing on-demand scene");
        return graph;
#else
        Check(mode == "source", "Expected the source profile");
        var reader = new PreviewLoader(input);
        var candidate = reader.Prepare();
        reader.Verify(candidate);
        return candidate.Graph;
#endif
    }

    private sealed record Card(ulong Button, ImageSlot Image, EffectPlan Plan, ulong Slot, UiBinding[] Bindings);

    private static Card Bind(AssetGraph graph, string panel, string scene, int index)
    {
        var node = graph.Assets[panel].GetProperty("children")[index];
        var children = node.GetProperty("children");
        string path = $"/children/{index}/children";
        string texture = graph.Targets[(panel, path + "/0/image")];
        string effect = graph.Targets[(panel, path + "/1/children/0/effect")];
        static ulong Id(JsonElement item) =>
            ulong.Parse(item.GetProperty("localId").GetString()!, CultureInfo.InvariantCulture);
        ulong button = Id(node), image = Id(children[0]), clip = Id(children[1]);
        ulong slot = Id(children[1].GetProperty("children")[0]), text = Id(children[2]);
        var sprite = new ImageSlot(image, Convert.ToUInt64(texture, 16), Id(children[0].GetProperty("image")));
        var plan = EffectPlan.FromGraph(graph, effect);
        var emitter = plan.Emitters.Single();
        Check(button == (ulong)(16 + index) && emitter.TextureGuid == sprite.Guid &&
              emitter.TextureLocalId == sprite.Slice, "Wrong placement, image or effect");
        var opacity = new FloatSlot(scene, [node.GetProperty("localId").GetString()!, "4"],
                                    "9", "11", "opacity", "d100000000000001", "2");
        return new Card(button, sprite, plan, slot, [
            new(button, Local: new UiStyle(index == 0 ? 0x183453ffu : 0x203048ffu), Clip: true),
            new(image, Opacity: opacity, Payload: image),
            new(clip, Clip: true),
            new(slot, Payload: slot),
            new(text, Local: new UiStyle(0xffc434ff))
        ]);
    }

    // Only the game's accepted reply can produce the playback event.
    private sealed class Reward(ulong owner)
    {
        private int pending;
        public int Requests { get; private set; }
        public int Grants { get; private set; }
        public ulong Event { get; private set; }

        public void Claim(ulong button)
        {
            Check(button == owner && pending == 0 && Grants == 0, "Unexpected claim");
            pending = ++Requests;
        }

        public void Reply(int request, bool granted)
        {
            Check(request != 0 && request == pending, "Missing or stale reply");
            pending = 0;
            if (!granted) return;
            ++Grants;
            Event = (ulong)request;
        }
    }

    private static object[] Hits(UiSession session, PaintFrame paint, string name)
    {
        var hits = new List<object>();
        void Probe(int x, int y, uint row)
        {
            var hit = session.HitTest(x, y);
            var expected = row == uint.MaxValue ? UiInput.Pass :
                           row == 5 && name == "disabled" ? UiInput.Block : UiInput.Receive;
            Check(hit.Row == row && hit.Input == expected && hit.Action == (expected == UiInput.Receive ? 1UL : 0UL),
                  $"Unexpected hit in {name} at ({x},{y})");
            hits.Add(new { x, y, hit.Input, hit.Row, hit.Action });
        }
        Probe(704, 262, 5);
        Probe(224, 262, 0);
        Probe(739, 262, 5);
        Probe(740, 262, uint.MaxValue);
        Probe(704, 293, 5);
        Probe(704, 294, 5);
        Probe(704, 302, uint.MaxValue);
        if (name == "sample")
        {
            // Select a real glyph pixel covered by a particle for the foreground hit.
            var mask = paint.Glyphs.Single(g => g.Row == 9);
            int best = 0, px = 0, py = 0;
            foreach (var q in paint.Commands)
            {
                if (q.Row != 8) continue;
                for (int y = Math.Max(q.Y, mask.Y); y < Math.Min(q.Y + q.Height, mask.Y + mask.Height); ++y)
                for (int x = Math.Max(q.X, mask.X); x < Math.Min(q.X + q.Width, mask.X + mask.Width); ++x)
                {
                    byte coverage = mask.Coverage[(y - mask.Y) * mask.Width + x - mask.X];
                    if (coverage > best) (best, px, py) = (coverage, x, y);
                }
            }
            Check(best > 0, "Missing text and star overlap");
            Probe(px, py, 5);
        }
        return hits.ToArray();
    }

    private static (List<object> Frames, object Fault, Reward Reward, int Bursts) Run(AssetGraph graph, Display display)
    {
        string panel = graph.Identities.ResolveKey("game:shop/panel", "", "");
        string scene = graph.Identities.ResolveKey("game:shop/main", "", "");
        Card left = Bind(graph, panel, scene, 0), right = Bind(graph, panel, scene, 1);
        var game = new Reward(right.Button);
        using var session = new UiSession();
        using var idle = new EffectPlayer(left.Plan, left.Button);
        using var player = new EffectPlayer(right.Plan, right.Button);
        var frames = new List<object>();
        ulong tick = 0, version = 0;
        int bursts = 0;

        PaintFrame Prepare(bool enabled, EffectSnapshot a, EffectSnapshot b)
        {
            ++version;
            var frame = new UiFrame(41, version, version, 1, Display.Width, Display.Height,
                Theme: new UiStyle(0xffffffff, "Microsoft YaHei UI", 24, 400));
            UiBinding[] bindings = [.. left.Bindings, .. right.Bindings];
            bindings[5] = bindings[5] with { Enabled = enabled };
            var layout = session.Prepare(graph, panel, frame, bindings, [UiAction.Invoke("claim", 1, game.Claim)]);
            Check(layout.Rows.Count == 10 && layout.Rows[1].Opacity == 1 && layout.Rows[6].Opacity == 0.5f
                  && layout.Origins[6].Opacity!.Placements.SequenceEqual(["17", "4"])
                  && layout.Rows[8].Clip == new UiRect(664, 242, 76, 52), "Projection or nested clip mismatch");
            return Composer.Build(layout, Display.Width, Display.Height, [left.Image, right.Image],
                                  [new(left.Slot, left.Plan, a), new(right.Slot, right.Plan, b)]);
        }

        void Capture(string name, PaintFrame paint, EffectSnapshot a, EffectSnapshot b, bool publish = true)
        {
            var draw = display.Draw(name, paint, session, publish);
            var shown = session.Shown!;
            Check(shown.Version == paint.Layout.Version && shown.Submission == version, "Wrong shown layout");
            var hits = Hits(session, paint, name);
            bool? invoked = null;
            if (name is "disabled" or "failed" or "ready")
            {
                invoked = session.InvokeAt(704, 262);
                Check(invoked == (name != "disabled"), "Activation mismatch");
                if (name == "failed") game.Reply(1, false);
                if (name == "ready") game.Reply(2, true);
            }
            frames.Add(new {
                name, draw.File, shown.Version, shown.Submission, published = publish, draw.Receipt,
                shown.Rows, draw.Quads, paint.Glyphs, particles = b.Particles.ToArray(), b.Report,
                states = b.States.ToArray(), leftLive = a.Report.Live, hits, invoked,
                game.Requests, game.Grants, game.Event, bursts
            });
        }
        (EffectSnapshot Left, EffectSnapshot Right) Advance(string name, uint deltaUs, ulong playback = 0)
        {
            ++tick;
            var a = idle.Read(idle.Step(tick, deltaUs));
            var b = player.Read(player.Step(tick, deltaUs, playback, 40, 20));
            uint accepted = name == "birth" ? 12u : 0u;
            uint live = name is "birth" or "sample" or "clip" ? 12u : 0u;
            var state = b.States.Span[0];
            Check(a.Report.Live == 0 && state.Requested == accepted && state.Accepted == accepted &&
                  state.Dropped == 0 && state.Live == live && b.Report.Duplicate == (name == "sample"),
                  $"Unexpected simulation at {name}");
            if (state.Accepted > 0) ++bursts;
            var paint = Prepare(name != "disabled", a, b);
            Capture(name, paint, a, b);
            if (name == "sample")
                foreach (string variant in new[] { "noFx", "noText", "wrong", "restore" })
                    Capture(variant, paint, a, b, false);
            return (a, b);
        }

        Advance("disabled", 1_000);
        var failed = Advance("failed", 1_000);
        var fault = display.Reject(Prepare(false, failed.Left, failed.Right), session);
        Advance("ready", 1_000);
        Advance("birth", 1_000, game.Event);
        Advance("sample", 125_000, game.Event);
        Advance("clip", 250_000);
        Advance("expired", 125_000);
        Check(game.Requests == 2 && game.Grants == 1 && bursts == 1, "Reward or playback repeated");
        return (frames, fault, game, bursts);
    }

    public static void Main(string[] args)
    {
        Check(args.Length == 16, "Expected eight option/value pairs");
        var options = args.Chunk(2).ToDictionary(pair => pair[0], pair => pair[1], StringComparer.Ordinal);
        string mode = options["--mode"], buildId = options["--build-id"], contentRevision = options["--revision"];
        string output = Path.GetFullPath(options["--out"]);
        Check(!Path.Exists(output), "Output must be new");
        var graph = Load(mode, options["--input"], buildId, contentRevision);
        Directory.CreateDirectory(output);
        (List<object> frames, object fault, Reward game, int bursts) result;
        using (var display = new Display(output, options["--content"], options["--compatibility"], options["--delivery"]))
            result = Run(graph, display);
        var json = new JsonSerializerOptions {
            IncludeFields = true, PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
            Converters = { new JsonStringEnumConverter() }
        };
        var evidence = new {
            mode, buildId, contentRevision, width = Display.Width, height = Display.Height, result.frames,
            result.fault, result.game.Requests, result.game.Grants, result.bursts
        };
        using (var file = new FileStream(Path.Combine(output, "evidence.json"), FileMode.CreateNew, FileAccess.Write))
            JsonSerializer.Serialize(file, evidence, json);
        Console.WriteLine(JsonSerializer.Serialize(new {
            mode, frames = result.frames.Count, result.game.Requests, result.game.Grants, result.bursts
        }, json));
    }
}
