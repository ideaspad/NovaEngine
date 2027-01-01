#nullable enable
using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.Loader;
using System.Threading.Tasks;
using static Nova.Application.BusinessFormat;

namespace Nova.Application;

// One selection for the lifetime of this process. The application owns the returned game.
internal sealed class BusinessBoot : IDisposable
{
    private readonly string saveRoot;
    private readonly BusinessStore store;
    private readonly BusinessStore.Launch launch;
    private bool created, started, finished;
    private Task? preparation;
    private Task? diagnostic;
    private BusinessManifest Manifest => launch.Image.Manifest;

    internal string Application => Manifest.Baseline.Application;
    internal string SdkId => Manifest.Baseline.Sdk;
    internal string Profile => Manifest.Baseline.Profile;
    internal string ModuleSha256 => Manifest.ModuleSha256;
    internal string BaselineSha256 => Manifest.BaselineSha256;
    internal string ManifestSha256 => launch.Image.Digest;
    internal string Version => Manifest.Version;
    internal string? Recovery => launch.Reason;

    private BusinessBoot(string saveRoot, BusinessStore store, BusinessStore.Launch launch)
        => (this.saveRoot, this.store, this.launch) = (saveRoot, store, launch);

    internal static BusinessBoot Open(string appDirectory, string saveRoot)
    {
        var directory = Path.TrimEndingDirectorySeparator(Path.GetFullPath(appDirectory));
        SeparateSaves(directory, saveRoot);
        var executing = Assembly.GetExecutingAssembly();
        Require(string.Equals(Path.Combine(directory, Host), executing.Location, StringComparison.OrdinalIgnoreCase),
                "host_path");
        string Tag(string key) => executing.GetCustomAttributes<AssemblyMetadataAttribute>()
            .Single(a => a.Key == key).Value ?? throw new InvalidDataException("host_metadata:" + key);
        var baseline = Installed(directory, Tag("Nova.Trust"));
        Require(baseline.Manifest.Baseline.Application == Tag("Nova.Project") &&
                baseline.Manifest.Baseline.Profile == Tag("Nova.Profile"), "host_binding");
        var store = new BusinessStore(saveRoot, baseline);
        return new BusinessBoot(saveRoot, store, store.Select());
    }

    internal void PrepareRealtime()
    {
        Require(!created && !finished && preparation == null, "health_invalid");
        if (launch.Attempt != null)
            preparation = Task.Run(() => store.PrepareConfirmation(launch));
    }

    internal void FinishPreparation()
    {
        var pending = preparation;
        preparation = null;
        pending?.GetAwaiter().GetResult();
    }

    internal IApplication Create()
    {
        Require(!created && !finished, "entry_already_called");
        created = true;
        Require(!AssemblyLoadContext.Default.Assemblies.Any(a => a.GetName().Name == "Game.Business"),
                "business_already_loaded");
        using var stream = new MemoryStream(launch.Image.Module, writable: false);
        var assembly = AssemblyLoadContext.Default.LoadFromStream(stream);
        var type = assembly.GetType(Entry, throwOnError: true)!;
        Require(type.Assembly == assembly && typeof(IApplication).IsAssignableFrom(type), "entry_abi");
        var game = (IApplication)(Activator.CreateInstance(type) ?? throw new InvalidDataException("entry_create"));
        started = true;
        return game;
    }

    private byte[] ConfirmSelection(ulong firstPresentedSubmission)
    {
        Require(started && !finished && preparation == null && firstPresentedSubmission != 0, "health_invalid");
        finished = true;
        store.Confirm(launch);
        // A local diagnostic receipt, not an authorization or a command channel.
        using var process = Process.GetCurrentProcess();
        return Serialize(new
        {
            schema = "nova.business.health.v1", pid = process.Id, startUtc = process.StartTime.ToUniversalTime(),
            confirmUtc = DateTime.UtcNow, application = Application, profile = Profile,
            moduleSha256 = ModuleSha256, manifestSha256 = ManifestSha256, baselineSha256 = BaselineSha256,
            version = Version, submission = firstPresentedSubmission, entry = Entry,
            generation = launch.Generation, attempt = launch.Attempt, recovery = Recovery
        });
    }

    internal void Confirm(ulong firstPresentedSubmission)
    {
        Record(ConfirmSelection(firstPresentedSubmission));
    }

    internal void ConfirmRealtime(ulong firstPresentedSubmission)
    {
        // The first frame commits the selection on the window thread. Only the
        // diagnostic file and its rotation cursor can wait for the disk elsewhere.
        byte[] receipt = ConfirmSelection(firstPresentedSubmission);
        diagnostic = Task.Run(() => Record(receipt));
    }

    internal void CheckDiagnostic()
    {
        if (diagnostic is { IsCompleted: true }) FinishDiagnostic();
    }

    private void FinishDiagnostic()
    {
        // Only the window thread consumes the task. Detach it before propagating
        // an error so disposal during unwinding cannot throw the same error again.
        var pending = diagnostic;
        diagnostic = null;
        pending?.GetAwaiter().GetResult();
    }

    private void Record(byte[] receipt)
    {
        string root = Path.Combine(saveRoot, "business");
        Plain(root);
        string guard = Path.Combine(root, "health.lock");
        using var writer = BusinessFormat.Writer(guard);
        int slot = (writer.ReadByte() + 1) % 32;
        string file = Path.Combine(root, $"health-{slot:D2}.json");
        if (File.Exists(file)) Plain(file);
        string temp = Path.Combine(root, $"health-{slot:D2}.next");
        if (File.Exists(temp)) Plain(temp);
        using (var output = new FileStream(temp, FileMode.Create, FileAccess.Write, FileShare.None))
        {
            output.Write(receipt);
            output.Flush(flushToDisk: true);
        }
        File.Move(temp, file, overwrite: true);
        writer.Position = 0;
        writer.WriteByte((byte)slot);
        writer.Flush(flushToDisk: true);
    }

    public void Dispose()
    {
        finished = true;
        try { FinishPreparation(); }
        finally { store.DiscardConfirmation(); }
        FinishDiagnostic();
    }
}
