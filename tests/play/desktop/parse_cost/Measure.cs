#nullable enable
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Security.Cryptography;
using System.Text.Json;
using Nova.Application;
using Nova.Assets;
using Nova.Gameplay;
using Nova.Language;

// A CPU user of the diagnostic business assemblies. No native window or device.
internal static class Measure
{
    private static readonly uint[] commands = new uint[3 + 10 * GameFrame.MaxSprites];
    private static readonly List<object> events = [];
    private static int frames;
    private static readonly int owner = Environment.CurrentManagedThreadId;
    private static long Now => Stopwatch.GetTimestamp();
    private static string Pin(ReadOnlySpan<byte> data) => Convert.ToHexStringLower(SHA256.HashData(data));

    private static void Check(bool ok, string what)
    {
        if (!ok) throw new InvalidDataException(what);
    }

    private static void Phase(string name) => events.Add(new { kind = "phase", name, frames, time = Now });

    private static void Count(string kind, string path, string value)
    {
        Check(owner == Environment.CurrentManagedThreadId, "unexpected decoder thread");
        var stack = kind == "graph" ? new StackTrace(false).GetFrames().Select(f => f.GetMethod())
            .Select(m => m?.DeclaringType?.FullName + "." + m?.Name).ToArray() : null;
        events.Add(new { kind, path, value, frames, time = Now, stack });
    }

    // The same wire format and controlled CPU acknowledgements as port_rules and badge_early.
    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame Borrow(Session session, ulong now, ulong dt,
                                           ReadOnlySpan<uint> input, Span<uint> commands);

    private static uint Texture(uint tag)
    {
        for (int i = 0; i < commands[2]; ++i)
            if (commands[10 + 10 * i] == tag) return commands[11 + 10 * i];
        return uint.MaxValue;
    }

    private static void Play(IApplication game, bool fall, uint width, uint height)
    {
        void Tick(EdgeKind? edge = null, uint x = 0, uint y = 0)
        {
            const ulong step = 10_000_000;
            uint[] input = [0x4e470002, width, height, 0, edge.HasValue ? 1u : 0u, 0, 0,
                            edge == EdgeKind.Capture ? 2u : 0u, 0, 256u | (uint)edge.GetValueOrDefault(), 1, x, y];
            commands[0] = input[0];
            commands[1] = commands[2] = 0;
            var frame = Borrow(default, (ulong)++frames * step, step, input.AsSpan(0, edge.HasValue ? 13 : 9), commands);
            game.Update(ref frame);
            game.Presented((ulong)frames);
            if (edge.HasValue)
                events.Add(new { kind = "edge", frames, time = Now, down = edge == EdgeKind.Capture, x, y });
        }
        void Tap(string action, uint x, uint y)
        {
            Phase(action + "Down");
            Tick(EdgeKind.Capture, x, y);
            Phase(action + "Up");
            Tick(EdgeKind.Uncapture, x, y);
        }
        void See(uint tag, uint? expected = null)
        {
            uint value = Texture(tag);
            Check(value != uint.MaxValue && (!expected.HasValue || expected.Value == value), "sprite " + tag);
            events.Add(new { kind = "sprite", frames, time = Now, tag, value });
        }

        Phase("firstUpdate");
        Tick();
        if (fall)
        {
            See(3101, 8);
            Tap("launch", 480, 490);
            Phase("enter");
            for (int i = 0; i < 8 && Texture(2100) == uint.MaxValue; ++i) Tick();
            See(2100);
            Phase("battle");
            const string route = "LRLRLRLR";
            for (int i = 0; i < 2499; ++i)
            {
                if (i < 2400 && i % 300 < 2)
                    Tick(i % 300 == 0 ? EdgeKind.Capture : EdgeKind.Uncapture,
                         route[i / 300] == 'L' ? 336u : 624u, 400);
                else Tick();
            }
            See(2100);
            Phase("settlement");
            Tick();
            See(3110);
            See(3406);
            Tap("return", 480, 490);
            Phase("hangar");
            for (int i = 0; i < 8 && Texture(3101) != 8; ++i) Tick();
            Tick();
            See(3101, 8);
        }
        else
        {
            See(7, 7);
            See(11, 11);
            Tap("language", width / 4, height * 85 / 100);
            Phase("translated");
            Tick();
            See(7, 8);
            See(11, 13);
            Tap("launch", width * 3 / 4, height * 85 / 100);
            Phase("flight");
            for (int i = 0; i < 100; ++i) Tick();
            See(11, 14);
            Tap("land", width * 3 / 4, height * 85 / 100);
            Phase("descent");
            for (int i = 0; i < 100; ++i) Tick();
            See(11, 13);
        }
        Phase("dispose");
    }

    // Fault injection only after disposal, only in an in-memory dictionary.
    private static void RejectBadInput(string content, string pin, string build)
    {
        var reader = PackReader.Open(content, pin, build);
        var copy = reader.Complete().ToDictionary(pair => pair.Key, pair => pair.Value);
        var catalog = JsonSerializer.Deserialize<JsonElement>(File.ReadAllBytes(Path.Combine(content, "catalog.json")));
        var definitions = catalog.GetProperty("assets").EnumerateObject()
            .Select(row => row.Value.GetProperty("document").GetProperty("sha256").GetString()!).ToHashSet();
        string target = copy.Where(item => definitions.Contains(Pin(item.Value.Span)))
                            .Select(pair => pair.Key).Order(StringComparer.Ordinal).Last();
        copy[target] = "{"u8.ToArray();
        try { PreviewLoader.Decode(copy); }
        catch (AssetFault ex) when (ex.Code == "invalid_json" && ex.File == target)
        {
            reader.Verify();
            events.Add(new { kind = "rejected", frames, time = Now, path = ex.File, code = ex.Code });
            return;
        }
        throw new InvalidDataException("malformed definition accepted");
    }

    private static int Main(string[] args)
    {
        var cfg = JsonSerializer.Deserialize<JsonElement>(File.ReadAllBytes("application.json"));
        string Field(string name) => cfg.GetProperty(name).GetString()!;
        string content = Path.GetFullPath(Field("content")), pin = Field("contentPin"), build = Field("buildId");
        var info = new StartInfo(content, pin, build, Path.GetFullPath(args[1]));
        AppContext.SetData("Nova.Test.Decode", (Action<string, string, string>)Count);
        var type = Assembly.LoadFrom(Path.GetFullPath(args[0])).GetType("Project.Game", true)!;
        string? error = null;
        try
        {
            Phase("construct");
            using (var game = (IApplication)Activator.CreateInstance(type)!)
            {
                Phase("start");
                game.Start(info);
                Play(game, Field("project") == "starfall", cfg.GetProperty("width").GetUInt32(),
                     cfg.GetProperty("height").GetUInt32());
            }
            Phase("negative");
            RejectBadInput(content, pin, build);
            Phase("end");
        }
        catch (Exception ex) { error = ex.ToString(); }
        Console.WriteLine(JsonSerializer.Serialize(new {
            project = Field("project"), module = Pin(File.ReadAllBytes(type.Assembly.Location)),
            reader = Pin(File.ReadAllBytes(typeof(AssetGraph).Assembly.Location)), frequency = Stopwatch.Frequency,
            pid = Environment.ProcessId, events, error }));
        return error == null ? 0 : 1;
    }
}
