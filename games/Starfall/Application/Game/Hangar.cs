#nullable enable
using System;
using System.Collections.Generic;
using System.Globalization;
using Nova.Authoring;
using Nova.Gameplay;
using Starfall;

namespace Project;

/// <summary>Each loaded hangar owns its motors, initial transforms and half-second preview clock.</summary>
internal sealed class Hangar
{
    internal sealed record Ship(ulong Placement, Thruster Motor, float Start, float Y, BoundObject Binding)
    {
        internal float Dx => Motor.Transform.Position.X - Start;
        internal float X => 320 + Dx;
        // A two-digit suffix is decoration. Source identity is always the full placement.
        internal uint Display => 100 + (uint)(Placement % 100);
        internal uint SpriteId { get; set; }
        internal uint Tag => 2000 + SpriteId;
    }

    private ulong elapsedNs;
    internal readonly List<Ship> Ships = [];

    internal Hangar(LoadedScene loaded)
    {
        var seen = new HashSet<ulong>();
        foreach (var binding in loaded.Bindings)
        {
            if (binding.TypeName != nameof(Thruster) || binding.Member != nameof(Thruster.Speed)) continue;
            var motor = binding.Object.GetRequiredComponent<Thruster>();
            var field = binding.Source;
            if (!ulong.TryParse(field.Source.Placements, NumberStyles.None, CultureInfo.InvariantCulture,
                                out ulong number) || number == 0 ||
                !seen.Add(number) || motor.GameObject.Scene != loaded.Scene ||
                motor.GameObject.Source != field.Source || !Equals(motor.Speed, field.Runtime))
                throw new InvalidOperationException("Expected one bound motor per direct ship placement.");
            Ships.Add(new(number, motor, motor.Transform.Position.X, 126 + 144 * Ships.Count, binding));
        }
        if (Ships.Count is < 1 or > 3) throw new InvalidOperationException("The hangar holds one to three ships.");
        // Draw IDs have 32 bits. Keep small direct IDs and assign large placements
        // disjoint local slots in numeric order, independently of the current row.
        foreach (var ship in Ships)
        {
            uint id = 10_000;
            foreach (var other in Ships)
                if (other.Placement < ship.Placement) ++id;
            ship.SpriteId = ship.Placement < 1_000 ? (uint)ship.Placement : id;
        }
    }

    internal float AdvanceBy(ulong ns)
    {
        ulong step = Math.Min(500_000_000UL - elapsedNs, ns);
        elapsedNs += step;
        return (float)(step * 1e-9);
    }

    internal void Draw(ref GameFrame frame)
    {
        HangarArt.Sky(ref frame);
        for (int i = 0; i < 3; ++i)
        {
            uint tag = 100 + (uint)i * 50;
            if (i >= Ships.Count)
            {
                HangarArt.Bay(ref frame, tag, 126 + 144 * i, 0);
                continue;
            }
            var ship = Ships[i];
            HangarArt.Bay(ref frame, tag, ship.Y, ship.Display);
            HangarArt.Hull(ref frame, tag + 40, ship.Tag, ship.X, ship.Y, ship.Display, ship.SpriteId);
        }
    }
}
