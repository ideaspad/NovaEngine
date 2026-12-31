#if !NOVA_DEV_SESSION || NOVA_SHIPPING
#error Only use this adapter with a development package.
#endif
#nullable enable

using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Text.Json;
using System.Threading.Tasks;
using Nova.Development;

// The launcher picks the executable and destination. No endpoint message can
// select files, choose another process, change launch options or supply code.
internal sealed class RewardHost(Process game, StreamWriter log, string folder, string session) : IObservedProject
{
    public IReadOnlyList<string> Commands { get; } = ["tap", "grant", "deny", "elapse"];
    public Observation Current { get; private set; } = null!;
    private static readonly string[] Binding = ["id", "runtimeGeneration", "applicationBuild", "languageBuild",
        "build", "revision", "mount", "device", "target", "targetGeneration", "width", "height", "viewport", "version"];

    private static void Require(bool valid)
    {
        if (!valid) throw new InvalidDataException("Unexpected response from the development game.");
    }

    private JsonElement Read(string name)
    {
        string? text = game.StandardOutput.ReadLineAsync().WaitAsync(TimeSpan.FromSeconds(45))
                           .GetAwaiter().GetResult();
        if (text == null) throw new EndOfStreamException();
        log.WriteLine(text);
        Require(text.Length <= 16384 && text.StartsWith(name + " ", StringComparison.Ordinal));
        var row = JsonSerializer.Deserialize<JsonElement>(text.AsSpan(name.Length + 1));
        if (name != "RF_GAME") Require(row.GetProperty("session").GetString() == session);
        return row;
    }

    private void CheckReply(string command)
    {
        var reply = Read("RF_REPLY");
        Require(reply.GetProperty("command").GetString() == command && reply.GetProperty("ok").GetBoolean());
    }

    private static ulong ReadId(JsonElement row, string key) => row.GetProperty(key).GetUInt64();

    private JsonElement ReadFrame(string command)
    {
        var frame = Read("RF_FRAME");
        CheckReply(command);
        ulong number = ReadId(frame, "frame");
        Require(number > 0 && ReadId(frame, "gameFrames") == number &&
                frame.GetProperty("redrawn").GetBoolean() == (command == "RECAPTURE"));
        foreach (string key in new[] { "id", "runtimeGeneration", "mount", "device", "value", "submission" })
            Require(ReadId(frame, key) != 0);
        foreach (string key in new[] { "build", "revision", "applicationBuild" })
            Require(frame.GetProperty(key).GetString()?.Length == 64);
        if (Current != null)
            foreach (var key in Binding)
                Require(JsonElement.DeepEquals(frame.GetProperty(key), Current.Frame.GetProperty(key)));
        string? file = frame.GetProperty("file").GetString();
        if (command == "GRANT")
            Require(frame.GetProperty("readback").GetString() == "failed" && file == null &&
                    frame.GetProperty("reason").GetString() == "capacity" &&
                    ReadId(frame, "requestedBytes") < ReadId(frame, "requiredBytes"));
        else
            Require(frame.GetProperty("readback").GetString() == "available" &&
                    file == $"{number}.rgba" && (ulong)new FileInfo(Path.Combine(folder, file)).Length ==
                        checked(ReadId(frame, "width") * ReadId(frame, "height") * 4));
        return frame;
    }

    private Observation Step(string command, Action? dispatched = null)
    {
        game.StandardInput.WriteLine(command);
        dispatched?.Invoke();
        var update = Read("RF_GAME");
        var frame = ReadFrame(command);
        foreach (string key in new[] { "id", "runtimeGeneration", "frame" })
            Require(ReadId(frame, key) == ReadId(update, key));
        Require(ReadId(frame, "frame") == (Current == null ? 1 : ReadId(Current.Frame, "frame") + 1));
        JsonElement state = update.GetProperty("state");
        Require(state.ValueKind == JsonValueKind.Object);
        return Current = new(state, frame);
    }

    public Observation Execute(string command, Action dispatched)
    {
        if (command == "tap")
        {
            Step("DOWN", dispatched);
            return Step("UP");
        }
        return Step(command switch
        {
            "grant" => "GRANT", "deny" => "DENY", "elapse" => "ELAPSE",
            _ => throw new ArgumentOutOfRangeException(nameof(command))
        }, dispatched);
    }

    public JsonElement Recapture(JsonElement original)
    {
        Require(JsonElement.DeepEquals(original, Current.Frame));
        game.StandardInput.WriteLine("RECAPTURE");
        var next = ReadFrame("RECAPTURE");
        foreach (string key in new[] { "frame", "submission", "records", "tags", "epoch", "gameFrames" })
            Require(JsonElement.DeepEquals(original.GetProperty(key), next.GetProperty(key)));
        Require(ReadId(original, "value") < ReadId(next, "value") && ReadId(original, "present") < ReadId(next, "present"));
        return next;
    }

    public static async Task<int> Main(string[] args)
    {
        if (args is not ["--dev-session", "--game", var exe, "--out", var directory, ..] ||
            args[5..] is not ([] or ["--allow-control"] or ["--disabled"] or ["--allow-control", "--disabled"]) ||
            !Console.IsInputRedirected || !Console.IsOutputRedirected || !OperatingSystem.IsWindows())
            return 2;
        string folder = Path.GetFullPath(directory);
        string session = Guid.NewGuid().ToString("N");
        if (Directory.Exists(folder) || !File.Exists(exe)) return 2;
        Directory.CreateDirectory(folder);
        var config = new ProcessStartInfo(Path.GetFullPath(exe))
        {
            WorkingDirectory = folder, CreateNoWindow = true, UseShellExecute = false,
            RedirectStandardInput = true, RedirectStandardOutput = true, RedirectStandardError = true,
            StandardInputEncoding = new UTF8Encoding(false), StandardOutputEncoding = new UTF8Encoding(false)
        };
        config.ArgumentList.Add(session);
        config.Environment["NOVA_REWARD_DISABLED"] = args[^1] == "--disabled" ? "1" : "0";
        using var log = new StreamWriter(File.Open(Path.Combine(folder, "stdout.log"), FileMode.CreateNew))
            { AutoFlush = true };
        using var errors = File.Open(Path.Combine(folder, "stderr.log"), FileMode.CreateNew);
        using var game = Process.Start(config) ?? throw new InvalidOperationException("Game launch failed.");
        var stderr = game.StandardError.BaseStream.CopyToAsync(errors);
        try
        {
            game.StandardInput.AutoFlush = true;
            var project = new RewardHost(game, log, folder, session);
            project.Step("OPEN");
            await LocalSession.Run(session, project, Array.IndexOf(args, "--allow-control", 5) >= 0);
            game.StandardInput.WriteLine("CLOSE");
            project.CheckReply("CLOSE");
        }
        finally
        {
            game.StandardInput.Close();
            if (!game.WaitForExit(35000)) game.Kill();
            await stderr;
        }
        return game.ExitCode;
    }
}
