// CPU capture only. Compile the installed language sources with the unmodified
// project to construct its internal GameFrame, as in the S1 model tests.
using System;
using System.IO;
using Desktop;
using Nova.Gameplay;

internal static class Capture
{
    public static void Main(string[] args)
    {
#if STARFALL
        Game2D game = new Board();
#else
        Game2D game = new Port();
#endif
        const ulong elapsed = 16_666_667;
        Span<uint> input = stackalloc uint[9 + 64 * 4];
        Span<uint> commands = stackalloc uint[GameFrame.HeaderWords + GameFrame.MaxSprites * GameFrame.SpriteWords];
        input.Clear();
        input[0] = 0x4e470002;
        input[1] = uint.Parse(args[1]);
        input[2] = uint.Parse(args[2]);
        using var output = new BinaryWriter(new FileStream(args[0], FileMode.CreateNew));
        int click = 3;
        for (uint frame = 1; frame <= 240; ++frame)
        {
            input[4..].Clear();
            if (click < args.Length && uint.Parse(args[click]) == frame)
            {
                input[4] = 2;
                for (int i = 0; i < 2; ++i)
                {
                    int at = 9 + 4 * i;
                    input[at] = 256 | (uint)(i == 0 ? EdgeKind.Capture : EdgeKind.Uncapture);
                    input[at + 1] = 1;
                    input[at + 2] = uint.Parse(args[click + 1]);
                    input[at + 3] = uint.Parse(args[click + 2]);
                }
                click += 3;
            }
            if (!GameHost.ValidInput(input)) throw new InvalidDataException($"input frame {frame}");
            commands.Clear();
            commands[0] = input[0];
            GameFrame sample = new(default, frame * elapsed, elapsed, input, commands);
            game.Update(ref sample);
            if (sample.SpriteCount == 0 || sample.ContentVersion != 0 ||
                GameFrame.HeaderWords != 3 || GameFrame.SpriteWords != 10)
                throw new InvalidDataException($"unexpected frame {frame}");
            foreach (uint word in commands.Slice(2, 1 + sample.SpriteCount * 10)) output.Write(word);
        }
        game.Stop(default);
        if (click != args.Length) throw new InvalidDataException("unused input");
    }
}
