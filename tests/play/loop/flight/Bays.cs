#nullable enable
using System;
using System.Collections.Generic;
using System.Globalization;
using Nova.Authoring;
using Nova.Gameplay;
using Starfall;

namespace Live;

// A unique set of motors for every instantiated copy, including additive loads.
internal sealed class Bays
{
    internal sealed record Ship(uint Number, Thruster Motor, float Start)
    {
        internal float Dx => Motor.Transform.Position.X - Start;
    }

    internal readonly Scene Owner;
    internal readonly List<Ship> Ships = [];

    internal Bays(LoadedScene loaded)
    {
        Owner = loaded.Scene;
        var seen = new HashSet<uint>();
        foreach (var binding in loaded.Bindings)
        {
            if (binding.TypeName != nameof(Thruster) || binding.Member != nameof(Thruster.Speed)) continue;
            var motor = binding.Object.GetRequiredComponent<Thruster>();
            var field = binding.Source;
            if (!uint.TryParse(field.Source.Placements, NumberStyles.None, CultureInfo.InvariantCulture,
                               out uint number) || number == 0 || number > uint.MaxValue - 2000 ||
                !seen.Add(number) || motor.GameObject.Scene != Owner ||
                motor.GameObject.Source != field.Source || !Equals(motor.Speed, field.Runtime))
                throw new InvalidOperationException("Expected one bound motor per direct ship placement.");
            Ships.Add(new(number, motor, motor.Transform.Position.X));
        }
        if (Ships.Count is < 1 or > 3) throw new InvalidOperationException("Expected 1-3 ships.");
    }

    internal object[] Draw(ref GameFrame frame)
    {
        HangarArt.Sky(ref frame);
        var rows = new object[Ships.Count];
        for (int i = 0; i < 3; ++i)
        {
            uint tag = 100 + (uint)i * 50;
            float y = 126 + 144 * i;
            if (i >= Ships.Count)
            {
                HangarArt.Bay(ref frame, tag, y, 0);
                continue;
            }
            var ship = Ships[i];
            var motor = ship.Motor;
            var obj = motor.GameObject;
            if (!motor.IsAlive || obj.Scene != Owner || Owner.World.Find(obj.Id) != obj)
                throw new InvalidOperationException("Expired Hangar placement.");
            float x = 320 + ship.Dx;
            uint hull = 2000 + ship.Number;
            HangarArt.Bay(ref frame, tag, y, ship.Number);
            HangarArt.Hull(ref frame, tag + 40, hull, x, y, ship.Number);
            rows[i] = new
            {
                placement = obj.Source!.Placements, speed = motor.Speed, dx = ship.Dx, x, y,
                objectId = obj.Id, componentId = motor.Id, tag = hull
            };
        }
        return rows;
    }
}
