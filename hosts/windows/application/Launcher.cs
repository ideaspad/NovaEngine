#nullable enable
using System;
using System.IO;
using System.Text;
using System.Text.Json;

namespace Nova.Application;

internal static class Launcher
{
    internal static void Send(object message)
    {
        // The apphost is a Windows GUI binary. A local developer can give it a
        // private stream, without inheriting or requiring a system console.
        if (output == null)
        {
            output = new StreamWriter(Console.OpenStandardOutput(), new UTF8Encoding(false))
            {
                NewLine = "\n", AutoFlush = true
            };
        }
        output.WriteLine(JsonSerializer.Serialize(message, Config.Json));
    }

    private static StreamWriter? output;

    [STAThread]
    private static int Main(string[] args)
    {
        string stage = "arguments";
        try
        {
#if NOVA_PACK_ONLY
            if (args.Length != 0) throw new ArgumentException("invalid_arguments");
#else
            var session = args switch
            {
                [] => null,
                ["--session", string path] => CaptureOptions.Read(path),
                _ => throw new ArgumentException("invalid_arguments")
            };
#endif
            // Never resolve a dependency, save path or asset against the shell's cwd.
            Directory.SetCurrentDirectory(Config.Root);
            stage = "installation";
            string saveRoot = Config.UserDirectory();
            using var boot = BusinessBoot.Open(Config.Root, saveRoot);
#if !NOVA_PACK_ONLY
            if (session == null)
#endif
                boot.PrepareRealtime();
            var app = Config.Read(boot);
            stage = "business";
            using var game = boot.Create();
            var timing = new PresentationClock();
            var info = new StartInfo(app.ContentDirectory, app.ContentPin, app.BuildId, saveRoot);
#if !NOVA_PACK_ONLY
            if (session == null)
#endif
                info = info with { SincePresentationNs = timing.Read };
            game.Start(info);
            // Overlap a new candidate's private journal flush with loading. Never
            // wait for that task between two visible frames.
            boot.FinishPreparation();
            stage = "window";
            int width = app.Width, height = app.Height, divisor = 0, phaseX = 0, phaseY = 0;
            bool passive = false;
#if !NOVA_PACK_ONLY
            if (session != null)
            {
                if (session.Width != 0) width = session.Width;
                if (session.Height != 0) height = session.Height;
                Config.CheckCanvas(width, height);
                divisor = session.Divisor;
                phaseX = session.PhaseX;
                phaseY = session.PhaseY;
                passive = session.Passive;
            }
#endif
            ulong count;
            using (var window = new Surface(width, height, app.Title,
                Path.Combine(Config.Root, app.Art), app.Compatibility, app.ArtPin, app.TextureId,
                divisor, phaseX, phaseY, passive, false,
#if !NOVA_PACK_ONLY
                realtimePreview: session == null,
#endif
                slots: app.Slots))
            {
                var loop = new FrameLoop(window, game, boot, timing);
                stage = "run";
#if !NOVA_PACK_ONLY
                if (session != null) loop.Record(app, session, saveRoot);
                else
#endif
                    loop.Play();
                count = loop.Frames;
                stage = "close";
            }
#if !NOVA_PACK_ONLY
            if (session != null) Send(new { ok = true, closed = true, frames = count });
#endif
            return 0;
        }
        catch (Exception error)
        {
            try
            {
                Send(new { ok = false, stage, reason = error.Message, type = error.GetType().Name });
            }
            catch (IOException) { } // Controller closed its stream.
            return 2;
        }
    }
}
