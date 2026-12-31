using System.Diagnostics.CodeAnalysis;
using System.Runtime.InteropServices;
using Foundation;
using UIKit;

#if !IOS
[assembly: System.Runtime.Versioning.SupportedOSPlatform("ios15.0")]
#endif

namespace Nova.IosProbe;

public static class Program
{
    [DynamicDependency(DynamicallyAccessedMemberTypes.All, typeof(UpdateScene))]
    public static void Main(string[] args) => UIApplication.Main(args, null, typeof(AppDelegate));
}

[Register("AppDelegate")]
public sealed class AppDelegate : UIApplicationDelegate { }

[Register("UpdateScene")]
public sealed class UpdateScene : UIWindowSceneDelegate
{
    public override UIWindow? Window { get; set; }
    private static readonly Lazy<UpdateSession> current = new(Create);
    private UpdateSession? session;
    private readonly UILabel status = new() { Lines = 0, TextAlignment = UITextAlignment.Center };
    private readonly UIButton stage = new(UIButtonType.System);

    private static UpdateSession Create()
    {
        if (!OperatingSystem.IsIOS() || RuntimeInformation.RuntimeIdentifier != "ios-arm64" ||
            RuntimeInformation.ProcessArchitecture != Architecture.Arm64)
            throw new PlatformNotSupportedException("physical_ios_arm64_required");
        var family = UIDevice.CurrentDevice.UserInterfaceIdiom switch
        {
            UIUserInterfaceIdiom.Phone => "iPhone",
            UIUserInterfaceIdiom.Pad => "iPad",
            _ => throw new PlatformNotSupportedException("unsupported_device")
        };
        var support = NSFileManager.DefaultManager.GetUrls(NSSearchPathDirectory.ApplicationSupportDirectory,
                                                            NSSearchPathDomain.User)[0].Path!;
        return new UpdateSession(NSBundle.MainBundle.BundlePath, Path.Combine(support, "RFPORT03"),
                                 Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments), family,
                                 UIDevice.CurrentDevice.SystemVersion, NSBundle.MainBundle.BundleIdentifier!);
    }

    private void Run(Action action)
    {
        try
        {
            action();
            status.Text = session!.Status + (session.Held ? "\nTerminate before confirmation." : "");
            stage.Enabled = session.CanStage;
        }
        catch (Exception error)
        {
            stage.Enabled = false;
            status.Text = $"Probe stopped · {error.GetType().Name}\n{error.Message}";
            Console.Error.WriteLine(status.Text);
            session = null;
        }
    }

    public override void WillConnect(UIScene scene, UISceneSession sessionInfo, UISceneConnectionOptions options)
    {
        if (scene is not UIWindowScene target || Window != null) return;
        var root = new UIView { BackgroundColor = UIColor.SystemBackground };
        var stack = new UIStackView(new UIView[] { status, stage })
        {
            Axis = UILayoutConstraintAxis.Vertical, Spacing = 24, TranslatesAutoresizingMaskIntoConstraints = false
        };
        root.AddSubview(stack);
        NSLayoutConstraint.ActivateConstraints([
            stack.CenterYAnchor.ConstraintEqualTo(root.CenterYAnchor),
            stack.LeadingAnchor.ConstraintEqualTo(root.SafeAreaLayoutGuide.LeadingAnchor, 20),
            stack.TrailingAnchor.ConstraintEqualTo(root.SafeAreaLayoutGuide.TrailingAnchor, -20)
        ]);
        stage.SetTitle("Verify and stage Candidates", UIControlState.Normal);
        stage.TouchUpInside += (_, _) => Run(() => session!.Stage());
        Window = new UIWindow(target) { RootViewController = new UIViewController { View = root } };
        Window.MakeKeyAndVisible();
        Run(() => session = current.Value);
    }

    public override void DidEnterBackground(UIScene scene)
    {
        if (session != null) Run(session.Background);
    }

    public override void DidBecomeActive(UIScene scene)
    {
        if (session != null) Run(session.Resume);
    }
}
