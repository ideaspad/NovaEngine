using System;
using System.Collections.Generic;
using System.Reflection;
using System.Runtime.Loader;
using Nova.Declarations;

static class BoundConsumer
{
    static int Created(Assembly assembly)
    {
        var counter = assembly.GetType("Demo.SpriteAudit")?.GetField("Created");
        return counter == null ? 0 : (int)counter.GetValue(null)!;
    }

    static void Check(string path, string expected)
    {
        var assembly = new AssemblyLoadContext(expected, isCollectible: true).LoadFromAssemblyPath(path);
        var modules = new Dictionary<string, Assembly> { ["Display"] = assembly };
        if (expected != "missing_provider")
            modules.Add("Gameplay", assembly);
        bool sprite = assembly.GetType("Demo.Sprite") != null;
        bool health = assembly.GetType("Demo.Health") != null;
        if (!health || sprite != (expected != "missing_type") || Created(assembly) != 0)
            throw new Exception($"unexpected assembly before binding {path}");

        bool success = TypeBinding.TryBind(ProjectContract.Managed, modules, out var table, out var diagnostic);
        if (Created(assembly) != 0)
            throw new Exception("constructor ran during preflight");
        if (expected != "ok")
        {
            if (success || table != null || diagnostic?.StartsWith(expected + " ", StringComparison.Ordinal) != true)
                throw new Exception($"wanted {expected}, got {diagnostic}");
            Console.WriteLine($"{diagnostic} Sprite={sprite} Health={health} created=0");
            return;
        }
        if (!success || table == null || diagnostic != null)
            throw new Exception($"bind failed {diagnostic}");
        object first = table.Create(0xd100000000000001UL);
        object second = table.Create(0xd100000000000101UL);
        if (first.GetType().FullName != "Demo.Sprite" || second.GetType().FullName != "Demo.Health" ||
            (float)first.GetType().GetField("Opacity")!.GetValue(first)! != 1f ||
            (float)second.GetType().GetField("RecoverySpeed")!.GetValue(second)! != 5f || Created(assembly) != 1)
            throw new Exception("wrong factory defaults or unexpected construction");
        Console.WriteLine($"ok Sprite={sprite} Health={health} created=1 {ProjectContract.CatalogDigest}");
    }

    static void Main(string[] args)
    {
        Check(args[0], "ok");
        Check(args[0], "missing_provider");
        Check(args[1], "signature_mismatch");
        Check(args[2], "missing_type");
        Check(args[3], "ok");
    }
}
