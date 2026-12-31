// RFC-0022-UIFX. A single compiled reward, in-memory pointer input and SDK sprite commands.
using System;
using System.IO;
using System.Text.Json;
using System.Text.Json.Serialization;
using Nova.Gameplay;

internal record Binding(string Op, string Field);
internal record Button(string Id, int X, int Y, int Width, int Height, Binding Enabled, string Action);
internal record Effect(string Id, string On, int Count, int LifetimeMs);
internal record Reward(int Version, Button Button, Effect Effect);

internal static class Program
{
    private static readonly JsonSerializerOptions Json = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        RespectRequiredConstructorParameters = true,
        RespectNullableAnnotations = true,
        UnmappedMemberHandling = JsonUnmappedMemberHandling.Disallow,
        AllowDuplicateProperties = false,
        MaxDepth = 4
    };

    private static void Check(bool condition, string reason)
    {
        if (!condition) throw new InvalidDataException(reason);
    }

    private static void Verify(Reward reward)
    {
        var (version, button, effect) = reward;
        Check(version == 1 && button.Id == "claim" && button.Action == "claim" &&
              button.Enabled == new Binding("read", "canClaim"), "unsupported version or button binding");
        Check(button.X is >= 0 and <= 4096 && button.Y is >= 0 and <= 4096 &&
              button.Width is >= 2 and <= 2048 && button.Height is >= 2 and <= 2048, "invalid button bounds");
        Check(effect.Id == "stars" && effect.On == button.Action, "unsupported effect or action");
        Check(effect.Count is >= 1 and < GameFrame.MaxSprites && effect.LifetimeMs is >= 1 and <= 10000,
              "invalid effect count or lifetimeMs");

        const uint claim = 1;
        var bounds = new UiRect(button.X, button.Y, button.Width, button.Height);
        var ui = new UiContext();
        var pool = new VfxPool(effect.Count);
        var style = new VfxStyle(Lifetime: effect.LifetimeMs / 1000f);
        int clicks = 0;
        uint[] input = new uint[9 + 4 * 64];
        input[0] = 0x4e470002;
        input[1] = input[2] = 8192;
        uint[] commands = new uint[GameFrame.HeaderWords + GameFrame.MaxSprites * GameFrame.SpriteWords];
        commands[0] = input[0];

        void Tap(bool canClaim, int x)
        {
            input[4] = 2;
            input[9] = 256 | (uint)EdgeKind.Capture;
            input[13] = 256 | (uint)EdgeKind.Uncapture;
            input[10] = input[14] = 1;
            input[11] = input[15] = (uint)x;
            input[12] = input[16] = (uint)(button.Y + button.Height / 2);
            Check(GameHost.ValidInput(input), "invalid host input");
            var frame = new GameFrame(default, 0, 0, input, commands);
            ui.Update(ref frame, [new UiButton(claim, bounds, canClaim)]);
            for (int i = 0; i < frame.EdgeCount; ++i)
            {
                if (ui.ClickedButton(i) != claim) continue;
                ++clicks;
                int emitted = pool.Burst(bounds.X + bounds.Width / 2, bounds.Y + bounds.Height / 2,
                                         effect.Count, style);
                Check(emitted == effect.Count, "incomplete burst");
            }
        }

        ReadOnlySpan<uint> Draw()
        {
            commands[2] = 0;
            var frame = new GameFrame(default, 0, 0, input, commands);
            frame.Draw(claim, bounds.X, bounds.Y, bounds.Width, bounds.Height);
            Check(pool.Draw(ref frame, 2) == pool.Count && frame.SpriteCount == pool.Count + 1, "draw count");
            return commands.AsSpan(0, GameFrame.HeaderWords + GameFrame.SpriteWords * frame.SpriteCount);
        }

        int center = button.X + button.Width / 2;
        Tap(false, center);
        int disabledClicks = clicks;
        Check(ui.Consumed(0) && ui.Consumed(1) && clicks == 0 && pool.Count == 0, "disabled button");
        Tap(true, button.X + button.Width);
        Check(clicks == 0 && pool.Count == 0, "right edge hit");
        Tap(true, center);
        Check(ui.ClickedButton(0) == 0 && ui.ClickedButton(1) == claim &&
              clicks == 1 && pool.Count == effect.Count, "expected one click and one burst on release");
        uint[] birth = Draw().ToArray();
        int count = (int)birth[2] - 1;
        static float Read(uint bits) => BitConverter.UInt32BitsToSingle(bits);
        var row = birth.AsSpan(GameFrame.HeaderWords, GameFrame.SpriteWords);
        var drawn = new UiRect(Read(row[2]), Read(row[5]), Read(row[0]), Read(row[4]));
        Check(drawn == bounds, "button command differs from layout");
        for (int i = 0; i < count; i++)
        {
            row = birth.AsSpan(GameFrame.HeaderWords + (i + 1) * GameFrame.SpriteWords, GameFrame.SpriteWords);
            Check(Read(row[2]) + Read(row[0]) / 2 == drawn.X + drawn.Width / 2 &&
                  Read(row[5]) + Read(row[4]) / 2 == drawn.Y + drawn.Height / 2, "wrong burst center");
        }
        bool redrawStable = Draw().SequenceEqual(birth);
        Check(redrawStable && count == effect.Count, "redraw changed birth commands");
        pool.Update(style.Lifetime / 2);
        Check(pool.Count == count && !Draw().SequenceEqual(birth), "particles did not advance");
        pool.Update(style.Lifetime / 2);
        Check(pool.Count == 0 && Draw()[2] == 1 && clicks == 1, "expiry or duplicate click");
        Console.WriteLine(JsonSerializer.Serialize(new
        {
            scope = "host-memory", drawn.X, drawn.Y, drawn.Width, drawn.Height,
            count, effect.LifetimeMs, disabledClicks, clicks, redrawStable, remaining = pool.Count
        }, Json));
    }

    public static int Main(string[] args)
    {
        try
        {
            Check(args.Length == 1, "expected one reward file");
            using var file = File.OpenRead(args[0]);
            Check(file.Length is > 0 and <= 4096, "invalid reward size");
            Verify(JsonSerializer.Deserialize<Reward>(file, Json) ?? throw new InvalidDataException("null reward"));
            return 0;
        }
        catch (Exception error) when (error is JsonException or IOException or InvalidDataException)
        {
            Console.Error.WriteLine($"reward.json: {error.Message}");
            return 1;
        }
    }
}
