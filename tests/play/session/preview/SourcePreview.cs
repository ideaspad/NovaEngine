#nullable enable
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text.Json;
using Nova.Authoring;
using Nova.DevSession;
using Nova.Gameplay;
using Nova.Generated;
#if !STARFALL
using Starport;
#endif

namespace Live;

// The host lends us a dedicated World and supplies the actual presentation
// receipt. Only the primary load draws. Additive copies still participate in
// simulation and in the list of live uses of each serialized field.
internal sealed class SourcePreview(World world, string project, string key,
                                   int width, int height, bool device = true) : IDisposable
{
    private sealed record Item(BoundObject Binding, SourceInstance Field, float Dx, ulong ComponentId);
    private sealed record Stage(SourceInstance[] Fields, Dictionary<uint, DrawTarget> Targets,
                                HashSet<uint> Blockers, int Draws, ulong Generation);
    private readonly PresentedSource recorder = new(width, height, device);
    private readonly string worldId = Guid.NewGuid().ToString("N");
    private readonly Dictionary<ulong, float> origins = [];
    private LoadedScene[] loads = [];
    private JsonElement discovery;
    private Dictionary<uint, AlphaMask> masks = [];
    private ulong mount;
    private Stage? pending;
    private bool disposed;

    internal void Reload(JsonElement discovery, int copies = 1)
    {
        ObjectDisposedException.ThrowIf(disposed, this);
        if (copies is < 1 or > 2 || pending != null) throw new InvalidOperationException("Invalid reload.");
        var planes = discovery.GetProperty("textureMasks")
            .Deserialize<Dictionary<uint, AlphaMask>>(JsonSerializerOptions.Web)
            ?? throw new InvalidOperationException("Missing texture masks.");
        foreach (var mask in planes.Values)
            if (mask.Width < 1 || mask.Height < 1 || mask.Alpha.Length != checked(mask.Width * mask.Height))
                throw new InvalidOperationException("Invalid texture coverage.");
        var prepared = ProjectScene.Prepare(project, key);
        if (prepared.Revision != discovery.GetProperty("contentRevision").GetString())
            throw new InvalidOperationException("Source changed during discovery.");

        // Single only replaces the primary scene. Acquire additive copies first
        // so a rejected primary never leaves a new copy attached to the old view.
        var staged = new LoadedScene[copies];
        try
        {
            for (int i = 1; i < copies; ++i) staged[i] = prepared.Load(world, LoadSceneMode.Additive);
            staged[0] = prepared.Load(world);
        }
        catch
        {
            foreach (var load in staged)
                if (load?.Scene.IsLoaded == true) world.Scenes.UnloadScene(load.Scene);
            throw;
        }
        recorder.Retire();
        foreach (var previous in loads)
            if (previous.Scene.IsLoaded) world.Scenes.UnloadScene(previous.Scene);
        loads = staged;
        masks = planes;
        this.discovery = discovery.Clone();
        ++mount;
        origins.Clear();
        foreach (var load in loads)
            foreach (var obj in load.Scene.Objects) origins.Add(obj.Id, obj.Transform.Position.X);
    }

    private bool Complete() =>
        loads.Length > 0 && world.Scenes.Main == loads[0].Scene && loads.Length == world.Scenes.Loaded.Count &&
        loads.All(load => load.Scene.IsLoaded) &&
        origins.Keys.ToHashSet().SetEquals(loads.SelectMany(load => load.Scene.Objects).Select(obj => obj.Id));

    private Item Read(LoadedScene load, BoundObject binding)
    {
        var obj = binding.Object;
        var field = binding.Source;
        var src = field.Source;
        var current = field.Current;
        if (obj.Scene != load.Scene || obj.Source != src || world.Find(obj.Id) != obj || !obj.IsAlive)
            throw new InvalidOperationException("Expired scene object.");
        object value = ProjectFactory.ReadValue(obj, current.TypeGuid, current.StableId,
                                                binding.Occurrence, out var component);
        if (!component.IsAlive || component.GameObject != obj)
            throw new InvalidOperationException("Expired component.");
        string name = binding.Member switch
        {
#if STARFALL
            "Speed" => "speed",
#else
            "State" => "state", "Width" => "width",
#endif
            _ => throw new InvalidOperationException("Unexpected preview field.")
        };
        var address = new
        {
            src.RootGuid, placements = src.Placements.Split('/', StringSplitOptions.RemoveEmptyEntries),
            node = src.LocalId, field.Component, current.TypeGuid, current.StableId, field = name
        };
        var layers = field.Layers.Select((layer, i) => new
        {
            layer.Layer, layer.Value, layer.File, layer.Path, sourceName = binding.SourceNames[i]
        }).ToArray();
        string loadId = load.Scene.InstanceId.ToString(CultureInfo.InvariantCulture);
        string objectId = obj.Id.ToString(CultureInfo.InvariantCulture);
        // Object IDs are never reused inside a World. Session, load and stable
        // field remain distinct even when multiple components share a node.
        string id = $"{worldId}/{loadId}/{objectId}/{component.Id}/{current.StableId}";
        var instance = new SourceInstance(id, worldId, loadId, objectId, obj.Id, true, address,
            layers, value, field.IsMasked || !Equals(value, field.Runtime), false);
        return new(binding, instance, obj.Transform.Position.X - origins[obj.Id], component.Id);
    }

    internal object Step(ref GameFrame frame)
    {
        ObjectDisposedException.ThrowIf(disposed, this);
        if (pending != null || frame.SpriteCount != 0 || frame.Width != width || frame.Height != height ||
            !Complete()) throw new InvalidOperationException("The source viewport is not ready.");
        world.Advance((float)(frame.ElapsedNs * 1e-9));
        world.EndFrame();
        if (!Complete()) throw new InvalidOperationException("Scene membership changed.");
        var fields = loads.SelectMany(load => load.Bindings.Select(binding => Read(load, binding))).ToArray();
        var primary = fields.Where(row => row.Binding.Object.Scene == world.Scenes.Main).ToArray();
        var targets = new Dictionary<uint, DrawTarget>();
        var blockers = new HashSet<uint>();
        var items = new List<object>();
        void Add(Item item, uint tag, uint texture, uint number, float x, float y)
        {
            var origin = item.Binding.Source;
            targets.Add(tag, new(item.Field, texture, number));
            items.Add(new
            {
                placement = origin.Source.Placements, id = item.Field.Id, value = item.Field.Runtime,
                dx = item.Dx, x, y, tag, objectId = item.Binding.Object.Id, componentId = item.ComponentId,
                layer = origin.Current.Layer, file = origin.Current.File, path = origin.Current.Path
            });
        }
#if STARFALL
        if (width != 960 || height != 540 || primary.Length > 3)
            throw new InvalidOperationException("Expected the three-bay Hangar.");
        HangarArt.Sky(ref frame);
        for (int i = 0; i < 3; ++i)
        {
            float y = 126 + 144 * i;
            uint tag = 100 + (uint)i * 50;
            if (i >= primary.Length) { HangarArt.Bay(ref frame, tag, y, 0); continue; }
            var item = primary[i];
            uint number = uint.Parse(item.Binding.Source.Source.Placements, CultureInfo.InvariantCulture);
            float x = 320 + item.Dx;
            uint hull = checked(2000 + number);
            HangarArt.Bay(ref frame, tag, y, number);
            HangarArt.Hull(ref frame, tag + 40, hull, x, y, number);
            Add(item, hull, 1, number, x, y);
        }
#else
        var buttons = primary.Where(row => row.Binding.Member == nameof(LaunchButton.Width))
            .ToDictionary(row => row.Binding.Object.GetRequiredComponent<LaunchButton>().State);
        var active = buttons.GetValueOrDefault(LaunchButton.ChineseGround) ?? buttons[LaunchButton.Shared];
        float scale = MathF.Min(width / 1080f, height / 1800f);
        float w = (float)active.Field.Runtime * scale, h = 152 * scale;
        float x = width * .75f, y = height * .85f, center = width / 2f, floor = height * .51f;
        frame.Draw(1, 0, 0, width, height, texture: 1);
        frame.Draw(2, .19f * width - 144 * scale, .34f * height - 96 * scale,
                   288 * scale, 192 * scale, texture: 2);
        frame.Draw(3, center - 300 * scale, .685f * height - 42 * scale, 600 * scale, 84 * scale, texture: 3);
        frame.Draw(5, center - 36 * scale, floor + 111 * scale, 72 * scale, 25 * scale, texture: 5);
        frame.Draw(4, center - 120 * scale, floor - 144 * scale, 240 * scale, 288 * scale, texture: 4);
        frame.Draw(7, center - 131 * scale, .123f * height - 70 * scale, 262 * scale, 140 * scale, texture: 8);
        frame.Draw(9, .25f * width - 189 * scale, y - h / 2, 378 * scale, h, texture: 10);
        blockers.Add(9); // Language switching is a game command with no editable width here.
        uint number = uint.Parse(active.Binding.Source.Source.Placements, CultureInfo.InvariantCulture);
        frame.Draw(11, x - w / 2, y - h / 2, w, h, texture: 13, objectId: number);
        Add(active, 11, 13, number, x, y);
#endif
        pending = new(fields.Select(row => row.Field).ToArray(), targets, blockers, frame.SpriteCount,
                      world.Scenes.MainGeneration);
        return new
        {
            revision = loads[0].Revision, catalog = loads[0].Fields.Digest,
            generation = pending.Generation, instance = loads[0].Scene.InstanceId, items
        };
    }

    internal JsonElement Present(ulong frame, ulong submission, bool submitted, bool presented,
                                 ReadOnlySpan<uint> rows)
    {
        ObjectDisposedException.ThrowIf(disposed, this);
        var stage = pending ?? throw new InvalidOperationException("No staged frame.");
        pending = null;
        if (rows.Length != stage.Draws * 10 || !Complete() || stage.Generation != world.Scenes.MainGeneration)
            throw new InvalidOperationException("Stale presentation.");
        return recorder.CaptureFrame(discovery, stage.Generation, mount, stage.Fields, true, stage.Targets,
            stage.Blockers, masks, frame, submission, submitted, presented, rows);
    }

    internal JsonElement Select(float x, float y)
    {
        ObjectDisposedException.ThrowIf(disposed, this);
        if (!Complete()) throw new InvalidOperationException("Stale viewport.");
        return recorder.Select(x, y);
    }

    public void Dispose()
    {
        if (disposed) return;
        disposed = true;
        foreach (var load in loads)
            if (load.Scene.IsLoaded) world.Scenes.UnloadScene(load.Scene);
    }
}
