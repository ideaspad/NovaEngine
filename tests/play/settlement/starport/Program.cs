using System;
using System.IO;
using System.Runtime.CompilerServices;
using System.Text.Json;
using Desktop;
using Nova.Gameplay;
using Nova.Language;
using Nova.Ui;

namespace StarportEvidence;

internal sealed record Step(string Name, string Action, ulong Ms, string Receipt, bool? RequireSwitch);
internal sealed record Change(ulong Instance, ulong Frame, Pose Before, Pose After);

internal sealed class Program(Buttons buttons)
{
    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame MakeFrame(Session session, ulong now, ulong elapsed,
                                               ReadOnlySpan<uint> input, Span<uint> commands);

    private Port game = null!;
    private LandingSession facts = null!;
    private Change? saved;
    private ulong now;
    private Pose State => new(game.Height, game.Launched, game.Chinese);

    private static void Check(bool pass, string name)
    {
        if (!pass) throw new InvalidDataException(name);
    }

    private void Close()
    {
        if (game == null) return;
        ulong owner = game.InstanceId;
        game.Stop();
        Check(facts.Close(owner) && !facts.SwitchPending && !facts.CanLaunch(owner) && !facts.Resume(owner) &&
              !facts.Observe(owner, game.CandidateVersion + 1, State, State, 0, true, true), "closed session");
    }

    private object Apply(Step step)
    {
        if (step.Action == "open")
        {
            Close();
            game = new Port();
            game.Stage(buttons);
            facts = new LandingSession(game.InstanceId, step.RequireSwitch!.Value);
            now = 0;
        }
        ulong instance = game.InstanceId, next = game.CandidateVersion + 1;
        Pose before = State;
        Check(facts.Current == before, "discontinuous pre-state");
        bool eligible = facts.CanLaunch(instance);
        bool lockedBefore = facts.Locked, landedBefore = facts.Landed;
        if (facts.SwitchPending)
        {
            ulong wrong = saved?.Instance ?? throw new InvalidDataException("missing old instance");
            Check(!facts.Observe(wrong, next, before, before, 0, true, true) &&
                  !facts.Observe(instance, next - 1, before, before, 0, true, true) &&
                  facts.SwitchPending && facts.Locked, "old retry receipt");
        }
        ulong? stale = null;
        if (step.Action == "resume")
        {
            game.Suspend();
            Check(facts.Suspend(instance) && !facts.CanLaunch(instance) &&
                  !facts.Observe(instance, next, before, before, 0, true, true), "suspended input");
            game.Resume();
            Check(facts.Resume(instance), "resume");
        }
        if (step.Action == "stale")
        {
            var old = saved ?? throw new InvalidDataException("missing old switch");
            Check(old.Instance != instance && old.Frame > next && old.Before == before && facts.Locked,
                  "stale control must otherwise qualify");
            Check(!facts.Observe(old.Instance, old.Frame, old.Before, old.After, 1, true, true) &&
                  !facts.Close(old.Instance) && facts.Locked, "old event reached new session");
            stale = old.Instance;
        }

        // Rejected fixture requests never reach gameplay. Independently reject
        // a fabricated success on the same candidate number without consuming it.
        bool denied = step.Action == "lift" && !eligible;
        if (!eligible && !before.Launched)
            Check(!facts.Observe(instance, next, before, before with { Launched = true }, 2, true, true),
                  "accepted impossible liftoff");
        bool left = step.Action is "switch" or "remember";
        bool tap = left || step.Action == "land" || (step.Action == "lift" && eligible);
        ulong hit = tap || denied ? game.HitTest(left ? 270 : 810, 1530).Action : 0;
        Span<uint> input = stackalloc uint[9 + 64 * 4];
        input.Clear();
        input[0] = 0x4e470002;
        input[1] = 1080;
        input[2] = 1800;
        if (tap)
        {
            input[4] = 2;
            for (int i = 0; i < 2; ++i)
            {
                int offset = 9 + 4 * i;
                input[offset] = 256u | (uint)(i == 0 ? EdgeKind.Capture : EdgeKind.Uncapture);
                input[offset + 1] = 1;
                input[offset + 2] = left ? 270u : 810u;
                input[offset + 3] = 1530;
            }
        }
        Span<uint> words = stackalloc uint[3 + GameFrame.MaxSprites * 10];
        words.Clear();
        words[0] = input[0];
        ulong dt = step.Ms * 1_000_000;
        var frame = MakeFrame(default, now += dt, dt, input, words);
        game.Update(ref frame);
        bool submit = step.Receipt != "fail-submit";
        bool present = step.Receipt == "accept";
        var ticket = game.Candidate ?? throw new InvalidDataException("no view");
        var status = game.Present(ticket, submit ? next : 0, present);
        Check(status == (present ? UiStatus.Ok : UiStatus.NotPresented) && game.CandidateVersion == next &&
              game.Present(ticket, next, true) == UiStatus.Stale, "bad display receipt");
        bool confirmed = status == UiStatus.Ok && game.PresentedVersion == next;
        Check(confirmed == present, "display version");
        Pose after = State;
        Check(facts.Observe(instance, next, before, after, game.Clicked, submit, confirmed), step.Name);
        Check(!facts.Observe(instance, next, after, after, 0, true, true), "reused frame");
        if (step.Action == "remember") saved = new(instance, next, before, after);

        return new
        {
            step, instance, frame = next, before, eligible, lockedBefore, landedBefore, denied, stale, hit,
            edges = frame.EdgeCount, game.Clicked, game.InputVersion, submitted = submit, game.PresentedVersion,
            status = status.ToString(), confirmed, after, facts.Landed, facts.Locked, facts.SwitchPending,
            canLaunch = facts.CanLaunch(instance), game.Time, game.Plume, game.ActiveRevision,
            rows = words.Slice(3, frame.SpriteCount * 10).ToArray()
        };
    }

    public static int Main()
    {
        try { Replay(); return 0; }
        catch (Exception error) { Console.Error.WriteLine(error); return 1; }
    }

    private static void Replay()
    {
        var options = new JsonSerializerOptions(JsonSerializerDefaults.Web);
#if NOVA_PACK_ONLY
        using var manifest = JsonDocument.Parse(File.ReadAllBytes("session.json"));
        var pin = manifest.RootElement.GetProperty("contentRevision").GetString();
        var id = manifest.RootElement.GetProperty("buildId").GetString();
        Check(Buttons.FactoryBuildId() == id, "factory_build_mismatch");
        var app = new Program(Buttons.Read(Path.GetFullPath("delivery"), pin, id));
#else
        var app = new Program(Buttons.Read(Path.GetFullPath("project"), null, null));
#endif
        foreach (var step in JsonSerializer.Deserialize<Step[]>(Console.OpenStandardInput(), options)!)
            Console.WriteLine(JsonSerializer.Serialize(app.Apply(step), options));
        app.Close();
    }
}
