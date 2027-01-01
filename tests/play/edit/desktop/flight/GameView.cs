#nullable enable
using System;
using System.Collections.Generic;
using System.Globalization;
using Nova.Authoring;
using Nova.Gameplay;
using Starfall;

namespace Live;

/// <summary>Starfall's fixed 960 x 540 service bays. The presentation host owns acceptance.</summary>
internal sealed class GameView : IDisposable
{
    private sealed record Ship(BoundObject Binding, Thruster Motor, uint Number, float Start);
    private sealed record Board(World World, LoadedScene Scene, Ship[] Ships);
    private Board? active;
    private Board? pending;
    private bool drawn;
    private bool disposed;

    internal void Stage(string directory, string? pin, string? buildId)
    {
        ObjectDisposedException.ThrowIf(disposed, this);
        Discard();
        var world = new World();
        try
        {
            var scene = ProjectScene.Load(world, directory, "starfall:hangar", pin, buildId);
            var ships = new List<Ship>();
            var seen = new HashSet<uint>();
            foreach (var binding in scene.Bindings)
            {
                if (binding.TypeName != nameof(Thruster) || binding.Member != nameof(Thruster.Speed)) continue;
                var field = binding.Source;
                string placement = field.Source.Placements;
                if (!uint.TryParse(placement, NumberStyles.None, CultureInfo.InvariantCulture, out uint number)
                    || number == 0 || number > uint.MaxValue - 2000 || !seen.Add(number))
                    throw new InvalidOperationException("Expected one Thruster per direct ship placement.");
                var motor = binding.Object.GetRequiredComponent<Thruster>();
                if (motor.GameObject.Scene != scene.Scene || motor.GameObject.Source != field.Source ||
                    !Equals(motor.Speed, field.Runtime))
                    throw new InvalidOperationException("The bound Thruster does not match its source.");
                ships.Add(new Ship(binding, motor, number, motor.Transform.Position.X));
            }
            if (ships.Count > 3)
                throw new InvalidOperationException("This Hangar has three service bays.");
            pending = new Board(world, scene, ships.ToArray());
        }
        catch
        {
            world.Dispose();
            throw;
        }
    }

    internal object Draw(ref GameFrame frame)
    {
        ObjectDisposedException.ThrowIf(disposed, this);
        var board = pending ?? active ?? throw new InvalidOperationException("Open the Hangar before drawing.");
        if (frame.Width != 960 || frame.Height != 540)
            throw new InvalidOperationException("Expected a 960 x 540 Hangar target.");

        drawn = false;
        board.World.Advance((float)(frame.ElapsedNs * 1e-9));
        board.World.EndFrame();
        HangarArt.Sky(ref frame);
        var items = new object[board.Ships.Length];
        for (int i = 0; i < 3; i++)
        {
            float y = 126 + i * 144;
            uint tag = 100 + (uint)i * 50;
            if (i >= board.Ships.Length)
            {
                HangarArt.Bay(ref frame, tag, y, 0);
                continue;
            }
            Ship ship = board.Ships[i];
            var motor = ship.Motor;
            var obj = motor.GameObject;
            if (!motor.IsAlive || obj.Scene != board.World.Scenes.Main || board.World.Find(obj.Id) != obj)
                throw new InvalidOperationException("The ship placement expired.");
            var origin = ship.Binding.Source;
            var source = origin.Source;
            var field = origin.Current;
            float dx = motor.Transform.Position.X - ship.Start;
            float x = 320 + dx;
            uint hullTag = 2000 + ship.Number;
            HangarArt.Bay(ref frame, tag, y, ship.Number);
            HangarArt.Hull(ref frame, tag + 40, hullTag, x, y, ship.Number);
            items[i] = new
            {
                placement = source.Placements, speed = motor.Speed, dx, x, y, tag = hullTag,
                rootGuid = source.RootGuid, assetGuid = source.AssetGuid, node = source.LocalId,
                component = origin.Component, typeGuid = field.TypeGuid, field = field.StableId,
                layer = field.Layer, file = field.File, path = field.Path,
                objectId = obj.Id, componentId = motor.Id
            };
        }
        drawn = true;
        return new
        {
            revision = board.Scene.Revision, catalog = board.Scene.Fields.Digest,
            generation = board.World.Scenes.MainGeneration, instance = board.Scene.Scene.InstanceId, items
        };
    }

    internal void Accept()
    {
        ObjectDisposedException.ThrowIf(disposed, this);
        if (pending == null) return;
        if (!drawn) throw new InvalidOperationException("Draw the candidate before accepting it.");
        var previous = active;
        active = pending;
        pending = null;
        previous?.World.Dispose();
    }

    internal void Discard()
    {
        var candidate = pending;
        pending = null;
        drawn = false;
        candidate?.World.Dispose();
    }

    public void Dispose()
    {
        if (disposed) return;
        disposed = true;
        try { Discard(); }
        finally { active?.World.Dispose(); }
    }
}
