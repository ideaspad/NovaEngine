#nullable enable
using Desktop;
using Nova.Gameplay;

namespace Project;

// Match the original PLAY AGAIN bevels and use only the existing white and
// spark slots. All coordinates below are relative to the flight result panel.
internal ref struct BadgeArtwork
{
    internal static readonly UiRect Bounds = new(652, 330, 210, 72);
    private const uint Ink = 0x0b1b39ff;
    private GameFrame canvas;
    private readonly Viewport view;
    private uint tag;

    private BadgeArtwork(GameFrame frame, Viewport view)
    {
        canvas = frame;
        this.view = view;
        tag = 3400;
    }

    internal static void Draw(ref GameFrame frame, Viewport view, string status, bool held, bool denied)
    {
        var art = new BadgeArtwork(frame, view);
        var (face, baseColor, text) = status switch
        {
            "claimed" => (0x83f7bbffu, 0x227677ffu, "OWNED"),
            "pending" => (0xafdaffffu, 0x365ba7ffu, "CHECK"),
            _ when denied => (0xff98abffu, 0x942e5affu, "DENIED"),
            _ => (0xffd16bffu, 0xb66430ffu, "CLAIM")
        };
        float y = held ? 3 : 0;
        art.Plate(6, baseColor);
        art.Plate(y, face);
        art.Box(15, 2 + y, 180, 2, 0xffffff89);
        art.Box(59, y + 15, 2, 36, 0x14254955);

        // Ribbon, diamond and bright inlay. A check replaces the star on credit.
        art.Quad(10, -5, 25, 0, 17, y + 35, Ink);
        art.Quad(10, 5, 32, 0, 17, y + 35, Ink);
        art.Quad(18, -18, 31, 18, 18, y + 9, Ink);
        if (status == "claimed")
        {
            art.Quad(8, -3, 22, 8, 3, y + 26, face);
            art.Quad(13, 3, 27, -13, 3, y + 32, face);
        }
        else art.Box(19, y + 15, 24, 24, face, 5);
        float x = 134 - (text.Length * 23 - 5) * .5f;
        foreach (char glyph in text)
        {
            art.Letter(glyph, x, y + 21);
            x += 23;
        }
    }

    private void Box(float x, float y, float w, float h, uint color, uint texture = 0) =>
        canvas.Draw(tag++, view.Px(Bounds.X + x), view.Py(Bounds.Y + y), w * view.S, h * view.S, color, texture);

    private void Quad(float a, float b, float x, float c, float d, float y, uint color = Ink) =>
        canvas.Transform(tag++, a * view.S, b * view.S, view.Px(Bounds.X + x),
                         c * view.S, d * view.S, view.Py(Bounds.Y + y), color);

    private void Plate(float y, uint color)
    {
        Box(12, y, 186, 66, color);
        Box(0, y + 12, 210, 42, color);
        Quad(12, -12, 12, 0, 12, y, color);
        Quad(12, 12, 186, 0, 12, y, color);
        Quad(12, 12, 0, 0, 12, y + 54, color);
        Quad(12, -12, 198, 0, 12, y + 54, color);
    }

    // The four short labels share a compact set of 18 × 24 flight glyphs.
    private void Letter(char glyph, float x, float y)
    {
        if (glyph is 'C' or 'D' or 'E' or 'H' or 'K' or 'L' or 'M' or 'N' or 'O') Box(x, y, 4, 24, Ink);
        if (glyph is 'C' or 'E' or 'O') Box(x, y, 18, 4, Ink);
        if (glyph is 'C' or 'E' or 'L' or 'O') Box(x, y + 20, 18, 4, Ink);
        if (glyph is 'H' or 'M' or 'N' or 'O') Box(x + 14, y, 4, 24, Ink);
        switch (glyph)
        {
            case 'A':
                Quad(4, -7, x + 7, 0, 24, y);
                Quad(4, 7, x + 7, 0, 24, y);
                Box(x + 4, y + 14, 10, 4, Ink);
                break;
            case 'D':
                Box(x, y, 14, 4, Ink);
                Box(x, y + 20, 14, 4, Ink);
                Box(x + 14, y + 4, 4, 16, Ink);
                Quad(4, 4, x + 10, 0, 4, y);
                Quad(4, -4, x + 14, 0, 4, y + 20);
                break;
            case 'E': Box(x, y + 10, 15, 4, Ink); break;
            case 'H': Box(x, y + 10, 18, 4, Ink); break;
            case 'I':
                Box(x + 2, y, 14, 4, Ink);
                Box(x + 2, y + 20, 14, 4, Ink);
                Box(x + 7, y, 4, 24, Ink);
                break;
            case 'K':
                Quad(5, -12, x + 13, 0, 14, y);
                Quad(5, 9, x + 4, 0, 14, y + 10);
                break;
            case 'M':
                Quad(4, 6, x + 1, 0, 14, y);
                Quad(4, -6, x + 13, 0, 14, y);
                break;
            case 'N': Quad(4, 13, x + 1, 0, 24, y); break;
            case 'W':
                Quad(4, 3, x, 0, 24, y);
                Quad(4, -4, x + 7, 0, 14, y + 10);
                Quad(4, 4, x + 7, 0, 14, y + 10);
                Quad(4, -3, x + 14, 0, 24, y);
                break;
        }
    }
}
