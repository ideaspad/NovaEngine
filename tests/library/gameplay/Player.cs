using Nova.Gameplay;

namespace Desktop;

internal sealed class Player(uint id, float start, uint color)
{
    private float x = start;
    private const int Y = 64;
    private const int Size = 32;

    public void Touch(int px, int py)
    {
        if (px >= x && px < x + Size && py >= Y && py < Y + Size)
            x += 4;
    }

    public void Draw(ref GameFrame frame) => frame.Draw(id, x, Y, Size, Size, color);
}
