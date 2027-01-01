#nullable enable
using System;
using System.Buffers;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using Nova.Assets;
using Nova.Gameplay;
using Nova.Generated;

namespace Nova.Authoring;

internal static class Program
{
#if NOVA_PACK_ONLY
    private const string Profile = "pack";
    private static readonly string[] Options = ["--key", "--delivery", "--pin", "--build-id"];
#else
    private const string Profile = "preview";
    private static readonly string[] Options = ["--key", "--project"];
#endif

    private static Dictionary<string, string> Parse(string[] args)
    {
        var values = new Dictionary<string, string>(StringComparer.Ordinal);
        for (int i = 0; i < args.Length; i += 2)
        {
            if (i + 1 >= args.Length || !Options.Contains(args[i]) ||
                string.IsNullOrWhiteSpace(args[i + 1]) || !values.TryAdd(args[i], args[i + 1]))
                throw new ArgumentException("Expected exactly " + string.Join(", ", Options));
        }
        if (values.Count != Options.Length)
            throw new ArgumentException("Expected exactly " + string.Join(", ", Options));
        return values;
    }

    // Complete the entire reply before writing to stdout. A failing component
    // must yield a single error object even after other fields were read.
    private static string Reply(Action<Utf8JsonWriter> write)
    {
        var buffer = new ArrayBufferWriter<byte>();
        using var json = new Utf8JsonWriter(buffer);
        json.WriteStartObject();
        write(json);
        json.WriteEndObject();
        json.Flush();
        return Encoding.UTF8.GetString(buffer.WrittenSpan);
    }

    // Keep the declared numeric precision, including uints above 2^24.
    private static void Number(Utf8JsonWriter json, string name, object value, string member)
    {
        switch (value)
        {
            case int i: json.WriteNumber(name, i); break;
            case uint u: json.WriteNumber(name, u); break;
            case float f: json.WriteNumber(name, f); break;
            default: throw new InvalidOperationException("Unreadable member " + member);
        }
    }

    // The generated read path references each readable getter directly,
    // retaining it even when the game itself only ever assigns the property.
    private static void Describe(Utf8JsonWriter json, BoundObject binding, float origin)
    {
        var obj = binding.Object;
        var field = binding.Source;
        var src = field.Source;
        var current = field.Current;
        if (!obj.IsAlive || obj.Source != src)
            throw new InvalidOperationException("Missing live object " + src.LocalId);
        var value = ProjectFactory.ReadValue(obj, current.TypeGuid, current.StableId, binding.Occurrence,
                                             out var component);
        if (!component.IsAlive || component.GameObject != obj)
            throw new InvalidOperationException("Missing live component " + current.TypeGuid);
        string member = binding.Member.TrimStart('@');
        json.WriteStartObject();
        json.WriteStartArray("placement");
        foreach (string id in src.Placements.Split('/', StringSplitOptions.RemoveEmptyEntries))
            json.WriteStringValue(id);
        json.WriteEndArray();
        json.WriteString("node", src.LocalId);
        json.WriteString("component", field.Component);
        json.WriteString("typeGuid", current.TypeGuid);
        json.WriteString("field", current.StableId);
        json.WriteString("layer", current.Layer);
        json.WriteString("type", binding.TypeName);
        json.WriteString("member", member);
        Number(json, "value", value, member);
        Number(json, "resolved", field.Runtime, member);
        json.WriteNumber("dx", obj.Transform.Position.X - origin);
        json.WriteString("rootGuid", src.RootGuid);
        json.WriteString("assetGuid", src.AssetGuid);
        json.WriteNumber("objectId", obj.Id);
        json.WriteNumber("componentId", component.Id);
        json.WriteString("file", current.File);
        json.WriteString("path", current.Path);
        json.WriteString("sourceName", binding.SourceNames[^1]);
        json.WriteStartArray("layers");
        for (int i = 0; i < field.Layers.Count; i++)
        {
            var entry = field.Layers[i];
            json.WriteStartObject();
            json.WriteString("layer", entry.Layer);
            json.WritePropertyName("value");
            entry.Value.WriteTo(json);
            json.WriteString("file", entry.File);
            json.WriteString("path", entry.Path);
            json.WriteString("sourceName", binding.SourceNames[i]);
            json.WriteEndObject();
        }
        json.WriteEndArray();
        json.WriteEndObject();
    }

    private static string Run(Dictionary<string, string> options)
    {
        using var world = new World();
        string key = options["--key"];
#if NOVA_PACK_ONLY
        string build = options["--build-id"];
        using (var factory = File.OpenRead(Path.Combine(AppContext.BaseDirectory, "Game.Factory.dll")))
            if (Convert.ToHexStringLower(SHA256.HashData(factory)) != build)
                throw new AssetFault("factory_build_mismatch", "Game.Factory.dll", "/buildId");
        var view = ProjectScene.Load(world, options["--delivery"], key, options["--pin"], build);
#else
        var view = ProjectScene.Load(world, options["--project"], key);
#endif
        var origins = view.Scene.Objects.ToDictionary(obj => obj.Id, obj => obj.Transform.Position.X);
        world.Advance(0.5f);
        world.EndFrame();
        if (!view.Scene.IsLoaded || world.Scenes.Main != view.Scene)
            throw new InvalidOperationException("Scene no longer active");
        return Reply(json =>
        {
            json.WriteBoolean("ok", true);
            json.WriteString("key", key);
            json.WriteString("profile", Profile);
            json.WriteString("catalog", view.Fields.Digest);
            json.WriteString("revision", view.Revision);
            json.WriteString("scene", view.Scene.Guid);
            json.WriteNumber("instance", view.Scene.InstanceId);
            json.WriteNumber("generation", world.Scenes.MainGeneration);
            json.WriteNumber("frame", 1);
            json.WriteNumber("seconds", 0.5f);
            json.WriteStartArray("items");
            foreach (var binding in view.Bindings)
                Describe(json, binding, origins[binding.Object.Id]);
            json.WriteEndArray();
        });
    }

    // Keep the top-level handler independent of project assemblies, including
    // the assembly defining AssetFault itself when a dependency is absent.
    private static string Failure(Exception error)
    {
        var fault = error as AssetFault;
        string code = error switch
        {
            AssetFault af => af.Code,
            ArgumentException => "invalid_arguments",
            FileNotFoundException => "missing_file",
            InvalidOperationException invalid when invalid.Message.StartsWith("factory_", StringComparison.Ordinal)
                => invalid.Message.Split(' ')[0],
            _ => error.GetType().Name
        };
        return Reply(json =>
        {
            json.WriteBoolean("ok", false);
            json.WriteString("code", code);
            json.WriteString("file", fault?.File ?? (error as FileNotFoundException)?.FileName);
            json.WriteString("path", fault?.Path);
            if (fault == null) json.WriteNull("offset");
            else json.WriteNumber("offset", fault.Offset);
            json.WriteString("message", error.Message);
        });
    }

    private static int Main(string[] args)
    {
        Console.OutputEncoding = new UTF8Encoding(false);
        var output = Console.Out;
        // Reserve stdout for a single JSON reply even when game scripts print diagnostics.
        Console.SetOut(Console.Error);
        try
        {
            output.WriteLine(Run(Parse(args)));
            return 0;
        }
        catch (Exception error)
        {
            string response;
            try { response = Failure(error); }
            catch (Exception problem) when (problem is FileNotFoundException or FileLoadException or BadImageFormatException)
            {
                response = Reply(json =>
                {
                    json.WriteBoolean("ok", false);
                    json.WriteString("code", "unavailable_assembly");
                    json.WriteString("message", problem.Message);
                });
            }
            output.WriteLine(response);
            return 2;
        }
        finally { Console.SetOut(output); }
    }
}
