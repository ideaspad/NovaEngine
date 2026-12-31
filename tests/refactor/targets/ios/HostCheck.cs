using Nova.IosProbe;

// Exercise the real managed state machine. These calls do not emulate UIKit.
if (args.Length != 1) return 2;
try
{
    var session = new UpdateSession(AppContext.BaseDirectory, Path.Combine(args[0], "store"),
                                    Path.Combine(args[0], "Documents"), "host", Environment.OSVersion.Version.ToString(),
                                    "host");
    if (session.Held)
    {
        Console.ReadLine(); // The harness must terminate this process at the checkpoint.
        return 2;
    }
    if (session.CanStage)
    {
        if (Console.ReadLine() != "stage") return 2;
        session.Stage();
        session.Background();
        session.Resume();
    }
    return 0;
}
catch (Exception error)
{
    Console.Error.WriteLine(error);
    return 1;
}
