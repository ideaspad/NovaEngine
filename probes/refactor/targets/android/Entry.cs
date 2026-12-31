using System.Runtime.InteropServices;
using System.Text.Json;

namespace Startup;

// RFPORT-02 only. All file names are fixed except for a run-specific hexadecimal nonce.
public sealed class Entry
{
    private readonly string root;
    private readonly string nonce;
    private readonly int[] points;
    private readonly ActivationStore store;
    private Launch launch = null!;
    private GameSession game = null!;
    private bool[] allowed = [];
    private bool cutConfirmation;

    private Entry(string root, string nonce)
    {
        if (nonce.Length != 24 || !nonce.All(char.IsAsciiHexDigit))
            throw new InvalidDataException("nonce");
        this.root = root;
        this.nonce = nonce;
        var install = Path.Combine(root, "fixed");
        byte[] content = File.ReadAllBytes(Path.Combine(install, "scores.json"));
        points = JsonSerializer.Deserialize<int[]>(content)!;
        store = new ActivationStore(Path.Combine(root, "slots"), Path.Combine(install, "baseline"),
                                    path => VerifiedPackage.ReadCandidate(path, content), Checkpoint);
    }

    private void Receipt(string step, string? staged = null, string? error = null)
    {
        var path = Path.Combine(root, nonce + "." + step + ".json");
        File.WriteAllBytes(path + ".next", JsonSerializer.SerializeToUtf8Bytes(new
        {
            nonce, step, pid = Environment.ProcessId, target = VerifiedPackage.ExecutionTarget,
            rawRid = RuntimeInformation.RuntimeIdentifier,
            os = RuntimeInformation.OSDescription,
            osArchitecture = RuntimeInformation.OSArchitecture.ToString(),
            processArchitecture = RuntimeInformation.ProcessArchitecture.ToString(),
            framework = RuntimeInformation.FrameworkDescription,
            android = OperatingSystem.IsAndroid(),
            androidPlatform = RuntimeInformation.IsOSPlatform(OSPlatform.Create("ANDROID")),
            linux = OperatingSystem.IsLinux(),
            runtime = Environment.Version.ToString(), version = launch.Package.Version,
            module = launch.Package.Digest, entry = "Business.Reward", points, allowed,
            reason = launch.Reason, generation = launch.Generation, attempt = launch.Attempt,
            staged, error
        }));
        File.Move(path + ".next", path, true);
    }

    private void Checkpoint(string point)
    {
        if (!cutConfirmation || point != "confirmed.before") return;
        // The harness terminates this process after seeing the receipt, while the
        // new journal is flushed and the old selection is still authoritative.
        Receipt("cut");
        Thread.Sleep(TimeSpan.FromSeconds(45));
        throw new TimeoutException("missed_cut");
    }

    private void Execute(string step)
    {
        if (step is "boot" or "hold")
        {
            if (game != null) throw new InvalidOperationException("duplicate_boot");
            cutConfirmation = step == "hold";
            launch = store.Select();
            game = new GameSession(launch, "");
            try { game.Initialize(); }
            catch (TypeLoadException)
            {
                Receipt("entry_failed", error: "missing_entry");
                return;
            }
            allowed = game.Step(points);
            if (launch.Attempt.HasValue) store.Confirm(game.ReportHealth());
            Receipt("boot");
            return;
        }

        if (step is not ("pause" or "resume")) throw new InvalidOperationException("step");
        string? staged = null, error = null;
        if (step == "resume")
        {
            string inbox = Path.Combine(root, "inbox");
            if (Directory.Exists(inbox))
            {
                try { staged = store.Stage(inbox).Manifest; }
                catch (InvalidDataException ex) { error = ex.Message; }
                Directory.Move(inbox, Path.Combine(root, nonce + ".consumed"));
            }
        }
        // Re-read the same content on resume and run the original session again.
        var scores = JsonSerializer.Deserialize<int[]>(File.ReadAllBytes(Path.Combine(root, "fixed", "scores.json")))!;
        if (!points.SequenceEqual(scores)) throw new InvalidDataException("content_changed");
        allowed = game.Step(scores);
        Receipt(step, staged, error);
    }

    public static Action<string> Open(string root, string nonce) => new Entry(root, nonce).Execute;

    // The build also exercises the very same host on Windows with separately
    // issued win-x64 manifests. This CLI is never used as a device receipt.
    public static void Main(string[] args)
    {
        var execute = Open(args[0], args[1]);
        foreach (string step in args.Skip(2)) execute(step);
    }
}
