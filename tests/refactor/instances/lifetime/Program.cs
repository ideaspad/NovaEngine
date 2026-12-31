using System;
using System.IO;

namespace RoomGame;

internal static class Program
{
    public static int Main(string[] args)
    {
        try
        {
            if (args.Length != 1 || !Directory.Exists(args[0]))
                throw new ArgumentException("Expected one directory containing the red and blue projects.");
            string projects = Path.GetFullPath(args[0]);
            Ownership.Run();
            AsyncFaults.Run();
            Readers.Run(projects);
            return 0;
        }
        catch (Exception error)
        {
            Console.Error.WriteLine(error);
            return 1;
        }
    }
}
