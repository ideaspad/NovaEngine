using Android.App;
using Android.Content.PM;
using Android.OS;
using Android.Widget;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.InteropServices;
using System.Runtime.Loader;
using System.Text.Json;

namespace Nova.Port;

[Activity(Name = "org.novaengine.rfport02.MainActivity", MainLauncher = true,
          LaunchMode = LaunchMode.SingleTask, Exported = true)]
public sealed class MainActivity : Activity
{
    private string root = "";
    private string nonce = "";
    private Action<string>? execute;
    private bool paused;
    private volatile bool ready;

    // VerifiedPackage checks assembly.Location. Re-materialize the exact APK bytes,
    // never an old private copy. The app contains no reference to Rule or Eligibility.
    [UnconditionalSuppressMessage("Trimming", "IL2026", Justification =
        "The two assemblies are immutable APK assets. The Android project roots their runtime dependencies.")]
    [UnconditionalSuppressMessage("Trimming", "IL2075", Justification =
        "Startup.Entry.Open is built into the untrimmed Host.dll asset.")]
    private Action<string> LoadClient(string nonce)
    {
        string install = Path.Combine(root, "fixed");
        Directory.CreateDirectory(Path.Combine(install, "baseline"));
        foreach (string name in new[] { "Host.dll", "Binding.dll", "scores.json", "baseline/Rule.dll",
                                        "baseline/manifest.json", "baseline/manifest.sig" })
        {
            var file = Path.Combine(install, name);
            using var input = Assets!.Open("fixed/" + name + ".bin");
            using (var output = File.Create(file + ".next")) input.CopyTo(output);
            using var frozen = new Java.IO.File(file + ".next");
            if (!frozen.SetReadOnly()) throw new IOException("freeze_failed");
            File.Move(file + ".next", file, overwrite: true);
        }
        var context = AssemblyLoadContext.Default;
        context.LoadFromAssemblyPath(Path.Combine(install, "Binding.dll"));
        var host = context.LoadFromAssemblyPath(Path.Combine(install, "Host.dll"));
        var open = host.GetType("Startup.Entry", throwOnError: true)!.GetMethod("Open")!;
        return (Action<string>)open.Invoke(null, [root, nonce])!;
    }

    private void ReportFailure(Exception exception)
    {
        ready = false;
        string path = Path.Combine(root, "failure.txt");
        using (var stream = File.Create(path + ".next"))
        {
            using var diagnostic = new Utf8JsonWriter(stream);
            diagnostic.WriteStartObject();
            diagnostic.WriteString("rawRid", RuntimeInformation.RuntimeIdentifier);
            diagnostic.WriteString("os", RuntimeInformation.OSDescription);
            diagnostic.WriteString("osArchitecture", RuntimeInformation.OSArchitecture.ToString());
            diagnostic.WriteString("processArchitecture", RuntimeInformation.ProcessArchitecture.ToString());
            diagnostic.WriteString("framework", RuntimeInformation.FrameworkDescription);
            diagnostic.WriteString("runtime", System.Environment.Version.ToString());
            diagnostic.WriteBoolean("android", OperatingSystem.IsAndroid());
            diagnostic.WriteBoolean("androidPlatform", RuntimeInformation.IsOSPlatform(OSPlatform.Create("ANDROID")));
            diagnostic.WriteBoolean("linux", OperatingSystem.IsLinux());
            diagnostic.WriteNumber("sdk", (int)Build.VERSION.SdkInt);
            diagnostic.WriteNumber("pid", System.Environment.ProcessId);
            diagnostic.WriteString("nonce", nonce);
            diagnostic.WriteEndObject();
        }
        File.AppendAllText(path + ".next", "\n" + exception);
        File.Move(path + ".next", path, overwrite: true);
    }

    private void RunStep(string operation)
    {
        try
        {
            execute!(operation);
            ready = !File.Exists(Path.Combine(root, nonce + ".entry_failed.json"));
        }
        catch (Exception ex) { ReportFailure(ex); }
    }

    protected override void OnCreate(Bundle? state)
    {
        base.OnCreate(state);
        root = FilesDir!.AbsolutePath;
        SetContentView(new TextView(this) { Text = "Nova RFPORT-02" });
        try
        {
            nonce = Intent?.GetStringExtra("run") ?? "";
            execute = LoadClient(nonce);
            string operation = Intent?.GetBooleanExtra("hold", false) == true ? "hold" : "boot";
            _ = Task.Run(() => RunStep(operation));
        }
        catch (Exception ex) { ReportFailure(ex); }
    }

    protected override void OnPause()
    {
        if (ready)
        {
            RunStep("pause");
            paused = true;
        }
        base.OnPause();
    }

    protected override void OnResume()
    {
        base.OnResume();
        if (paused && ready)
        {
            paused = false;
            RunStep("resume");
        }
    }
}
