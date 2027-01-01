using System;
using System.Collections.Generic;
using System.Linq;
using System.Runtime.CompilerServices;
using System.Text.Json;
using Desktop;
using Nova.Gameplay;
using Nova.Language;

internal sealed record Source(string Directory, string? Pin, string? BuildId);
internal sealed record Event(string Session, string Step, uint Width, uint Height,
                             string Edge, int X, int Y, ulong DtNs, string? Load,
                             string Receipt, bool Independent);
internal sealed record Request(Dictionary<string, Source> Sources, Event[] Events);
internal sealed record Sprite(uint Tag, uint Slot, float X, float Y, float W, float H, byte Alpha);

// Test host only. Feed the same frame protocol as PLCASE-02, this time using
// the installed Nova.Language.dll that the SceneAssets project also consumes.
internal sealed class Playback
{
    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame NewFrame(Session session, ulong now, ulong elapsed,
                                             ReadOnlySpan<uint> input, Span<uint> commands);
    private const int Header = 3, Stride = 10;
    private readonly Port game;
    private Buttons? active;
    private Sprite? visible;
    private ulong clock;

    private Playback(bool independent) => game = new Port { Independent = independent };

    private object Record(Event item, Dictionary<string, Source> sources)
    {
        var candidate = active;
        if (item.Load is string name)
        {
            var source = sources[name];
            candidate = Buttons.Read(source.Directory, source.Pin, source.BuildId);
        }
        game.Stage(candidate ?? throw new InvalidOperationException("Load before play"));
        if (item.Independent != game.Independent) throw new ArgumentException("Changed viewport binding");
        var (submitted, presented) = item.Receipt switch
        {
            "accept" or "reopen" => (true, true),
            "fail-submit" when item is { Edge: "idle", DtNs: 0, Load: not null } => (false, false),
            "fail-present" when item is { Edge: "idle", DtNs: 0, Load: not null } => (true, false),
            _ => throw new ArgumentException(item.Receipt)
        };
        Span<uint> input = stackalloc uint[9 + 64 * 4];
        input.Clear();
        input[0] = 0x4e470002;
        input[1] = item.Width;
        input[2] = item.Height;
        input[7] = item.Edge is "down" or "held" ? 2u : 0u;
        bool edge = item.Edge is "down" or "up";
        if (edge)
        {
            input[4] = 1;
            input[9] = (uint)(item.Edge == "down" ? EdgeKind.Capture : EdgeKind.Uncapture) | 256u;
            input[10] = 1;
            input[11] = unchecked((uint)item.X);
            input[12] = unchecked((uint)item.Y);
        }
        else if (item.Edge is not ("idle" or "held"))
            throw new ArgumentException(item.Edge);

        Span<uint> commands = stackalloc uint[Header + GameFrame.MaxSprites * Stride];
        commands.Clear();
        commands[0] = input[0];
        clock += item.DtNs;
        var frame = NewFrame(default, clock, item.DtNs, input, commands);
        game.Update(ref frame);
        var sprites = new Sprite[frame.SpriteCount];
        for (int i = 0; i < sprites.Length; i++)
        {
            var row = commands.Slice(Header + i * Stride, Stride);
            if (row[1] != 0 || row[3] != 0) throw new InvalidOperationException("Unexpected rotation");
            sprites[i] = new(row[7], row[8], BitConverter.UInt32BitsToSingle(row[2]),
                             BitConverter.UInt32BitsToSingle(row[5]), BitConverter.UInt32BitsToSingle(row[0]),
                             BitConverter.UInt32BitsToSingle(row[4]), (byte)(row[6] & 255));
        }

        // An injected receipt tests candidate isolation only. The observer has no window.
        if (presented)
        {
            game.Accept(item.Load != null);
            active = candidate;
            visible = sprites.Single(s => s.Tag == 11);
        }
        return new { input = item, sprites, game.Drawn, submitted, presented, visible, revision = active!.Revision,
                     candidate = candidate.Revision, entries = candidate.Entries, game.Holding,
                     clicked = game.Click(edge), consumed = game.Consumed(edge) };
    }

    private static int Main()
    {
        var options = new JsonSerializerOptions { PropertyNamingPolicy = JsonNamingPolicy.CamelCase };
        var request = JsonSerializer.Deserialize<Request>(Console.OpenStandardInput(), options)!;
#if NOVA_PACK_ONLY
        // Match the installed SceneClient. The loader validates the catalog
        // against this ID, while the host owns verification of its actual DLL.
        string buildId = Buttons.FactoryBuildId();
        if (request.Sources.Values.Any(source => source.BuildId != buildId))
        {
            Console.WriteLine(JsonSerializer.Serialize(new { ok = false, code = "factory_build_mismatch",
                file = "Game.Factory.dll", path = "/buildId" }));
            return 2;
        }
#endif
        var sessions = new Dictionary<string, Playback>();
        using var writer = new Utf8JsonWriter(Console.OpenStandardOutput());
        writer.WriteStartArray();
        foreach (var item in request.Events)
        {
            if (!sessions.TryGetValue(item.Session, out var session) || item.Receipt == "reopen")
                sessions[item.Session] = session = new Playback(item.Independent);
            JsonSerializer.Serialize(writer, session.Record(item, request.Sources), options);
        }
        writer.WriteEndArray();
        writer.Flush();
        return 0;
    }
}
