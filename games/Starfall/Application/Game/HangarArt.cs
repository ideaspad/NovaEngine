#nullable enable
using System;
using Nova.Gameplay;

namespace Project;

/// <summary>Bay lights and silhouettes use the same texture slots as the flight.</summary>
internal static class HangarArt
{
    private const uint Ship = 1, Gem = 2, Spark = 5, Stars = 6;

    // Bay number, hull tint and running lights follow the placement, even when it changes row.
    private static (uint Light, uint Paint) Livery(uint number) => (number % 4) switch
    {
        0 => (0x62fff0ff, 0xecffffff),
        1 => (0xffc971ff, 0xffe5a4ff),
        2 => (0xbf9affff, 0xd6bbffff),
        _ => (0xff87afff, 0xffbdd5ff)
    };

    private static uint Fade(uint color, uint alpha) => (color & 0xffffff00) | alpha;

    internal static void Sky(ref GameFrame frame)
    {
        frame.Draw(1, 0, 0, 960, 540, texture: Stars);
        // Open the right side of the gantry toward the ringed planet.
        frame.Transform(2, 646, -22, 0, 0, 32, 0, 0x091b35f6);
        frame.Draw(3, 0, 31, 624, 1, 0x6399cfab);
        frame.Draw(4, 50, 18, 145, 3, 0x6cfff3ff);
        frame.Draw(5, 202, 18, 318, 3, 0x315370ff);
        for (uint i = 0; i < 3; i++)
            frame.Transform(6 + i, 9, -8, 576 + i * 14, 0, 12, 12, 0x6cfff3c8);
        frame.Transform(9, 624, 22, 0, 0, 32, 508, 0x091b35f6);
        frame.Draw(10, 0, 508, 624, 1, 0x6399cfab);
        frame.Draw(11, 50, 519, 470, 3, 0x315370ff);
        frame.Draw(12, 50, 519, 145, 3, 0x6cfff3b0);
        // Three 88 labels light all their segments. Budget 12 + 3 * 38 + 2 = 128.
    }

    // Up to 32 commands per occupied bay including both seven-segment digits.
    internal static void Bay(ref GameFrame frame, uint tag, float y, uint number)
    {
        uint color = number == 0 ? 0x65819aff : Livery(number).Light;
        frame.Transform(tag++, 788, -46, 0, 0, 120, y - 60, 0x02091f8a);
        frame.Transform(tag++, 782, -46, 0, 0, 114, y - 57, number == 0 ? 0x0c214748u : 0x0a2445b0u);
        frame.Transform(tag++, 165, -32, 0, 0, 114, y - 57, 0x0b2142fc);
        frame.Draw(tag++, 0, y - 57, 782, 1, Fade(color, 120));
        frame.Draw(tag++, 0, y + 56, 736, 1, Fade(color, 80));
        frame.Transform(tag++, 3, -32, 162, 0, 114, y - 57, color);
        frame.Draw(tag++, 177, y, 482, 1, Fade(color, 85));
        // Calibrate against the zero, +20px and +40px positions without moving the ruler.
        for (int i = 0; i < 3; i++)
            frame.Draw(tag++, 319 + 20 * i, y + (i == 0 ? 44 : 49), 2, i == 0 ? 12 : 7, Fade(color, 166));
        for (int i = 0; i < 2; i++)
        {
            uint light = Fade(color, i == 0 ? 202u : 108u);
            frame.Transform(tag++, 7, 14, 676 + i * 23, 0, 18, y - 18, light);
            frame.Transform(tag++, 7, -14, 690 + i * 23, 0, 18, y, light);
        }
        if (number == 0)
        {
            frame.Draw(tag++, 64, y - 2, 19, 4, color);
            frame.Draw(tag, 97, y - 2, 19, 4, color);
            return;
        }
        frame.Draw(tag++, 15, y - 21, 38, 38, texture: Gem);
        for (int i = 0; i < 3; i++)
            frame.Transform(tag++, 14, -4, 63 + i * 20, 0, 5, y + 30,
                            i <= number % 4 ? color : 0x284575ff);
        Digit(ref frame, ref tag, 60, y - 4, number / 10 % 10, color);
        Digit(ref frame, ref tag, 95, y - 4, number % 10, color);
    }

    private static void Digit(ref GameFrame frame, ref uint tag, float x, float y, uint value, uint color)
    {
        // Bits go clockwise from the top. Bit 6 controls the crossbar.
        ReadOnlySpan<byte> glyphs = [0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f];
        int mask = glyphs[(int)value];
        if ((mask & 1) != 0) frame.Draw(tag++, x + 3, y - 22, 19, 4, color);
        if ((mask & 2) != 0) frame.Draw(tag++, x + 21, y - 18, 4, 16, color);
        if ((mask & 4) != 0) frame.Draw(tag++, x + 21, y + 2, 4, 16, color);
        if ((mask & 8) != 0) frame.Draw(tag++, x + 3, y + 18, 19, 4, color);
        if ((mask & 16) != 0) frame.Draw(tag++, x, y + 2, 4, 16, color);
        if ((mask & 32) != 0) frame.Draw(tag++, x, y - 18, 4, 16, color);
        if ((mask & 64) != 0) frame.Draw(tag++, x + 3, y - 2, 19, 4, color);
    }

    internal static void Hull(ref GameFrame frame, uint tag, uint hullTag, float x, float y,
                              uint number, uint spriteId)
    {
        var (light, paint) = Livery(number);
        frame.Draw(tag++, x - 118, y - 14, 106, 28, light, Spark);
        frame.Draw(tag++, x - 102, y - 1, 66, 2, 0xf1ffffff);
        frame.Draw(tag++, x - 84, y - 17, 57, 10, light, Spark);
        frame.Draw(tag++, x - 84, y + 7, 57, 10, light, Spark);
        // Rotate the original upward-facing 96px art clockwise about its centre.
        frame.Transform(tag, 0, -94, x + 51, 94, 0, y - 46, 0x020823c9, Ship);
        frame.Transform(hullTag, 0, -96, x + 48, 96, 0, y - 48, paint, Ship, spriteId);
    }
}
