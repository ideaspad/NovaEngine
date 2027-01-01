using System;
using System.Collections.Generic;
using System.Linq;
using System.Runtime.CompilerServices;
using System.Text.Json;
using System.Text.Json.Serialization;
using Desktop;
using Nova.Gameplay;
using Nova.Language;
using Nova.Ui;

internal sealed record Source(string Directory, string? Pin, string? BuildId);
internal sealed record Event(string Session, string Step, uint Width, uint Height, string Skin,
    bool Overlap, bool WrongOrder, bool AlternateTitle, bool Independent, bool Enabled,
    string Edge, int X, int Y, ulong DtNs, string? Load, string Operation, string Receipt);
internal sealed record Request(Dictionary<string, Source> Sources, Event[] Events);
internal sealed record Sprite(uint Tag, uint Slot, uint Rgba, float X, float Y, float W, float H);

// Supply the public GameFrame wire format without creating a window. Receipts
// in this harness are synthetic, including successful presentation.
internal sealed class Replay
{
    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame NewFrame(Session session, ulong now, ulong elapsed,
                                             ReadOnlySpan<uint> input, Span<uint> commands);

    private Port game;
    private UiDisplay? prior;
    private ulong now, sequence;
    private readonly ulong target;

    private Replay(ulong target, bool independent)
    {
        this.target = target;
        game = new Port { Target = target, WorldId = target, Independent = independent };
    }

    private static void Fill(Span<uint> input, Event e)
    {
        input.Clear();
        input[0] = 0x4e470002;
        input[1] = e.Width;
        input[2] = e.Height;
        input[7] = e.Edge is "down" or "held" ? 2u : 0u;
        input[4] = e.Edge switch
        {
            "idle" or "held" => 0,
            "down" or "up" => 1,
            "tap" or "missing" => 2,
            _ => throw new ArgumentException(e.Edge)
        };
        for (int i = 0; i < input[4]; ++i)
        {
            int offset = 9 + 4 * i;
            var kind = i == 1 || e.Edge == "up" ? EdgeKind.Uncapture : EdgeKind.Capture;
            input[offset] = (uint)kind | (e.Edge == "missing" ? 0u : 256u);
            input[offset + 1] = 1;
            input[offset + 2] = unchecked((uint)e.X);
            input[offset + 3] = unchecked((uint)e.Y);
        }
    }

    private static Sprite[] Decode(ReadOnlySpan<uint> commands)
    {
        var sprites = new Sprite[commands[2]];
        for (int i = 0; i < sprites.Length; ++i)
        {
            var row = commands.Slice(3 + i * 10, 10);
            if (row[1] != 0 || row[3] != 0) throw new InvalidOperationException("Unexpected rotation");
            sprites[i] = new(row[7], row[8], row[6],
                             BitConverter.UInt32BitsToSingle(row[2]), BitConverter.UInt32BitsToSingle(row[5]),
                             BitConverter.UInt32BitsToSingle(row[0]), BitConverter.UInt32BitsToSingle(row[4]));
        }
        return sprites;
    }

    private object Record(Event e, Dictionary<string, Source> sources)
    {
        switch (e.Operation)
        {
            case "blur": game.CancelCaptures(); break;
            case "resume": game.Suspend(); game.Resume(); break;
            case "reopen":
                game.Stop();
                game = new Port { Target = target, WorldId = target, Independent = e.Independent };
                break;
            case "frame": break;
            default: throw new ArgumentException(e.Operation);
        }
        if (game.Independent != e.Independent) throw new InvalidOperationException("Changed control role");
        if (e.Load is string key)
        {
            Source source = sources[key];
            game.Stage(Buttons.Read(source.Directory, source.Pin, source.BuildId));
        }
        game.Skin = Enum.Parse<PortSkin>(e.Skin);
        game.Overlap = e.Overlap;
        game.WrongOrder = e.WrongOrder;
        game.AlternateTitle = e.AlternateTitle;
        game.FlightEnabled = e.Enabled;
        var hit = game.HitTest(e.X, e.Y);
        var stack = game.Shown?.HitStack(e.X, e.Y);
        var before = game.Active;
        var beforeSubmission = game.PresentedSubmission;
        var beforeBinding = game.Shown?.Frame.BindingGeneration;
        Span<uint> input = stackalloc uint[9 + 64 * 4];
        Fill(input, e);
        Span<uint> commands = stackalloc uint[3 + 10 * GameFrame.MaxSprites];
        commands.Clear();
        commands[0] = input[0];
        var frame = NewFrame(default, now += e.DtNs, e.DtNs, input, commands);
        game.Update(ref frame);
        var candidate = game.Candidate ?? throw new InvalidOperationException("Missing UI display");
        if (prior != null && game.Present(prior, sequence, true) != UiStatus.Stale)
            throw new InvalidOperationException("Late display replaced a candidate");
        prior = candidate;
        bool submitted = e.Receipt != "fail-submit";
        ulong submission = submitted ? ++sequence : 0;
        var status = game.Present(candidate, submission, e.Receipt == "accept");
        if (game.Present(candidate, submission, true) != UiStatus.Stale)
            throw new InvalidOperationException("Duplicate display accepted");
        return new
        {
            input = e, now, hit, stack, before, beforeSubmission, beforeBinding, submission, status,
            game.Target, game.TargetGeneration, game.WorldId, game.InstanceId, game.InputVersion,
            game.CandidateVersion, game.PresentedVersion, game.PresentedSubmission,
            candidateBinding = candidate.Frame.BindingGeneration, shownBinding = game.Shown?.Frame.BindingGeneration,
            game.Chinese, game.Launched, game.Height, game.Time, game.Plume, game.Clicked,
            game.Consumed, game.Routes, game.Holding, game.Drawn, game.Active, game.ActiveRevision,
            sprites = Decode(commands), commands = candidate.Commands
        };
    }

    private static void Main()
    {
        var options = new JsonSerializerOptions { PropertyNamingPolicy = JsonNamingPolicy.CamelCase };
        options.Converters.Add(new JsonStringEnumConverter());
        var request = JsonSerializer.Deserialize<Request>(Console.OpenStandardInput(), options)!;
#if NOVA_PACK_ONLY
        if (request.Sources.Values.Any(s => s.BuildId != Buttons.FactoryBuildId()))
            throw new InvalidOperationException("Wrong factory for the selected delivery");
#endif
        var sessions = new Dictionary<string, Replay>();
        using var writer = new Utf8JsonWriter(Console.OpenStandardOutput());
        writer.WriteStartArray();
        foreach (var item in request.Events)
        {
            if (!sessions.TryGetValue(item.Session, out var replay))
                sessions.Add(item.Session, replay = new Replay((ulong)sessions.Count + 1, item.Independent));
            JsonSerializer.Serialize(writer, replay.Record(item, request.Sources), options);
        }
        foreach (var replay in sessions.Values) replay.game.Stop();
        writer.WriteEndArray();
        writer.Flush();
    }
}
