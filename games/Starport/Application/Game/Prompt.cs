using Nova.Gameplay;

namespace Project;

// A short pixel-art prompt above the control to press. Uses the game's
// existing badge sprite and solid brush in both languages.
internal static class Prompt
{
    private static readonly string[] Retry =
    [
        "11110 11111 11111 11110 10001",
        "10001 10000 00100 10001 10001",
        "10001 10000 00100 10001 01010",
        "11110 11110 00100 11110 00100",
        "10100 10000 00100 10100 00100",
        "10010 10000 00100 10010 00100",
        "10001 11111 00100 10001 00100"
    ];
    private static readonly string[] RetryZh =
    [
        "00000111110 01000001010",
        "01111100000 00100001000",
        "11111111111 00011111111",
        "00000100000 00000001000",
        "01111111110 11111101000",
        "01000100010 00101001000",
        "01111111110 00101000100",
        "01000100010 00101000100",
        "01111111110 00111011101",
        "00000100000 00101100011",
        "11111111111 00000000001"
    ];
    private static readonly string[] Switch =
    [
        "01111 10001 11111 11111 01111 10001",
        "10000 10001 00100 00100 10000 10001",
        "10000 10001 00100 00100 10000 10001",
        "01110 10101 00100 00100 10000 11111",
        "00001 10101 00100 00100 10000 10001",
        "00001 10101 00100 00100 10000 10001",
        "11110 01010 11111 00100 01111 10001"
    ];
    private static readonly string[] SwitchZh =
    [
        "01000000000 00100010000",
        "01000111111 00100111100",
        "01000010001 11101001000",
        "01011010001 00100010000",
        "11100010001 00101111110",
        "01000010001 00101010010",
        "01000010001 01101010010",
        "01010010001 10111111111",
        "01100100001 00100010000",
        "01001000001 00100101000",
        "00010000110 01101000111"
    ];

    internal static void Draw(ref GameFrame frame, float scale, bool chinese, bool left)
    {
        float x = frame.Width * (left ? .25f : .75f);
        float y = frame.Height * .85f - 152 * scale;
        frame.Draw(50, x - 150 * scale, y - 38 * scale, 300 * scale, 76 * scale, texture: 15);
        frame.Draw(51, x - 14 * scale, y + 34 * scale, 28 * scale, 8 * scale, 0x48d8ccff);
        frame.Draw(52, x - 7 * scale, y + 42 * scale, 14 * scale, 8 * scale, 0x48d8ccff);

        var rows = left ? (chinese ? SwitchZh : Switch) : (chinese ? RetryZh : Retry);
        float cell = (chinese ? 4 : 6) * scale;
        float top = y - rows.Length * cell * .5f;
        float start = x - rows[0].Length * cell * .5f;
        uint tag = 200;
        for (int i = 0; i < rows.Length; ++i)
        {
            var row = rows[i];
            for (int j = 0; j < row.Length;)
            {
                if (row[j] != '1') { ++j; continue; }
                int first = j++;
                while (j < row.Length && row[j] == '1') ++j;
                frame.Draw(tag++, start + first * cell, top + i * cell,
                           (j - first) * cell, cell, 0x17244dff);
            }
        }
    }
}
