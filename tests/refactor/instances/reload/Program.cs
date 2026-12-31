using System;
using System.IO;

namespace RoomGame;

internal static class Program
{
    public static int Main(string[] args)
    {
        try
        {
            if (args.Length != 2 || !Directory.Exists(args[0]) || args[1] is not ("normal" or "reordered" or "shadow"))
                throw new ArgumentException("Expected a fixture directory and normal, reordered or shadow.");
            string root = Path.GetFullPath(args[0]);
            Refresh.Run(root, args[1]);
            Rejected.Run(root, args[1]);
            return 0;
        }
        catch (Exception error)
        {
            Console.Error.WriteLine(error);
            return 1;
        }
    }
}
