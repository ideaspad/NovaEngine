#nullable enable
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;
using Nova.Assets;
using Nova.Gameplay;

namespace Nova.Tests.Types;

internal sealed class Session(string name, int identity) : IDisposable
{
#if STARFALL
    private const string SceneKey = "starfall:hangar";
    private const string TrackedType = nameof(Starfall.Thruster);
#else
    private const string SceneKey = "starport:port";
    private const string TrackedType = nameof(Starport.LaunchButton);
#endif
    private readonly World world = new();
    private LoadedScene? loaded;
    private ulong frame;
    private Dictionary<ulong, float> origins = new();

    public void Dispose() => world.Dispose();

    private void Replace(JsonElement input)
    {
        string Text(string key) => input.GetProperty(key).GetString() ?? throw new ArgumentException(key);
        InstanceArgument? argument = null;
        if (input.TryGetProperty("argument", out var row))
        {
#if STARFALL
            if (row.EnumerateObject().Count() != 2 || !row.TryGetProperty("speed", out var speed))
                throw new ArgumentException("expected placement and speed");
            string placement = row.GetProperty("placement").GetString()!;
            ArgumentException.ThrowIfNullOrWhiteSpace(placement);
            argument = new(placement, nameof(Starfall.Thruster), JsonSerializer.SerializeToElement(new { speed }),
                static (obj, source) =>
                {
                    // The factory must already have set the authored speed.
                    // This case exercises a separate per-instance game input.
                    var thruster = obj.GetRequiredComponent<Starfall.Thruster>();
                    if (!Equals(thruster.Speed, source.Asset.Runtime))
                        throw new InvalidOperationException("wrong_bound_component");
                    thruster.Speed = (float)source.Runtime;
                });
#else
            throw new ArgumentException("argument is a Starfall test input");
#endif
        }
#if NOVA_PACK_ONLY
        if (input.TryGetProperty("project", out _)) throw new ArgumentException("pack expected");
        var candidate = ProjectScene.Load(world, Text("pack"), SceneKey, Text("pin"), Text("buildId"), argument);
#else
        if (input.TryGetProperty("pack", out _)) throw new ArgumentException("project expected");
        var candidate = ProjectScene.Load(world, Text("project"), SceneKey, argument: argument);
#endif
        loaded = candidate;
        origins = candidate.Scene.Objects.ToDictionary(item => item.Id, item => item.Transform.Position.X);
        world.Advance(0.5f);
        world.EndFrame();
        ++frame;
    }

    private object Describe(BoundObject binding)
    {
        var obj = binding.Object;
        var field = binding.Source;
        var source = field.Source;
        var current = field.Current;
        if (!obj.IsAlive || obj.Scene != world.Scenes.Main || obj.Source != source || world.Find(obj.Id) != obj)
            throw new InvalidOperationException("stale_object");
#if STARFALL
        var actual = obj.GetRequiredComponent<Starfall.Thruster>();
        float value = actual.Speed;
        int? state = null;
#else
        var actual = obj.GetRequiredComponent<Starport.LaunchButton>();
        float value = actual.Width;
        var stateField = loaded!.Bindings.SingleOrDefault(b => b.Object == obj &&
            b.Source.Component == field.Component && b.Source.Current.StableId == "2");
        int? state = stateField == null ? null : actual.State;
        if (stateField != null && !Equals(state, stateField.Source.Runtime))
            throw new InvalidOperationException("wrong_bound_state");
#endif
        if (!actual.IsAlive || actual.GameObject != obj || !Equals(value, field.Runtime))
            throw new InvalidOperationException("wrong_bound_component");
        var layers = field.Layers.Select((entry, index) => new
        {
            layer = entry.Layer, value = entry.Value, file = entry.File, path = entry.Path,
            sourceName = binding.SourceNames[index]
        });
        return new
        {
            placement = source.Placements, node = source.LocalId, component = field.Component,
            typeGuid = current.TypeGuid, field = current.StableId, layer = current.Layer, value, state,
            dx = actual.Transform.Position.X - origins[obj.Id], file = current.File, path = current.Path,
            sourceName = binding.SourceNames[^1], runtimeOverride = field.IsMasked,
            rootGuid = source.RootGuid, assetGuid = source.AssetGuid,
            objectId = obj.Id, componentId = actual.Id, layers
        };
    }

    private object View(Exception? failure)
    {
        var main = world.Scenes.Main;
        if (main != loaded?.Scene || main != null && (!main.IsLoaded || main.World != world))
            throw new InvalidOperationException("inconsistent_main_scene");
        var fault = failure as AssetFault;
        var code = failure switch
        {
            null => null,
            AssetFault af => af.Code,
            FileNotFoundException => "missing_assembly",
            BadImageFormatException or FileLoadException => "invalid_assembly",
            TypeLoadException or MissingMemberException => "incompatible_assembly",
            InvalidOperationException invalid => invalid.Message.Split(' ')[0],
            _ => failure.GetType().Name
        };
        return new
        {
            ok = failure == null, code, message = failure?.Message, file = fault?.File,
            path = fault?.Path, offset = fault?.Offset,
            process = Environment.ProcessId, session = name, world = identity, frame,
            generation = world.Scenes.MainGeneration, instance = main?.InstanceId,
            active = main != null, revision = loaded?.Revision, catalog = loaded?.Fields.Digest,
            items = loaded?.Bindings.Where(b => b.TypeName == TrackedType && b.Source.Current.StableId == "1")
                .Select(Describe).ToArray() ?? []
        };
    }

    public object Request(JsonElement input)
    {
        try
        {
            if (input.TryGetProperty("observe", out var observe) && observe.GetBoolean())
            {
                if (input.TryGetProperty("project", out _) || input.TryGetProperty("pack", out _))
                    throw new ArgumentException("observe cannot load");
            }
            else Replace(input);
        }
        catch (Exception failure) { return View(failure); }
        return View(null);
    }
}

internal static class Program
{
    private static void Main()
    {
        Console.InputEncoding = Console.OutputEncoding = new UTF8Encoding(false);
        var sessions = new Dictionary<string, Session>(StringComparer.Ordinal);
        try
        {
            while (Console.ReadLine() is string line)
            {
                try
                {
                    var input = JsonElement.Parse(line, new() { AllowDuplicateProperties = false });
                    string name = input.TryGetProperty("session", out var key) ? key.GetString()! : "main";
                    ArgumentException.ThrowIfNullOrWhiteSpace(name);
                    if (!sessions.TryGetValue(name, out var session))
                        sessions.Add(name, session = new Session(name, sessions.Count + 1));
                    Console.WriteLine(JsonSerializer.Serialize(session.Request(input)));
                }
                catch (Exception failure)
                {
                    Console.WriteLine(JsonSerializer.Serialize(new
                    {
                        ok = false, code = failure.GetType().Name, message = failure.Message
                    }));
                }
            }
        }
        finally
        {
            foreach (var session in sessions.Values) session.Dispose();
        }
    }
}
