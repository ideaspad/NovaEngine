namespace Desktop;

// Top-left origin. Terrain is independent of occupants, so moving a battery
// off a socket reveals it again. Battery IDs are stable within a level.
internal sealed class Puzzle
{
    public const int Width = 9, Height = 7, LevelCount = 3;
    private const int UndoCapacity = 256;

    // # wall, . socket, $ battery, @ courier. Each map is one row-major string.
    private static readonly string[] Maps =
    {
        "#########" +
        "#       #" +
        "#  # #  #" +
        "# @ $ . #" +
        "#  # #  #" +
        "#       #" +
        "#########",

        "#########" +
        "#  #    #" +
        "#  $  . #" +
        "# @ #.  #" +
        "#  $  # #" +
        "#       #" +
        "#########",

        "#########" +
        "#.  #  .#" +
        "#  $ $  #" +
        "#  #@#  #" +
        "#   $   #" +
        "#  #  . #" +
        "#########"
    };

    private readonly record struct Change(int Offset, bool Pushed);
    private readonly Change[] history = new Change[UndoCapacity];
    private readonly byte[] boxes = new byte[Width * Height];
    private int player, undoCount;
    private string Terrain => Maps[Level - 1];

    public int Level { get; private set; } = 1;
    public int Steps { get; private set; }
    public int PlayerX => player % Width;
    public int PlayerY => player / Width;
    public int BoxCount { get; private set; }
    public int Matched { get; private set; }
    public bool Won => Matched == BoxCount;
    public bool Complete => Won && Level == LevelCount;
    public bool CanUndo => undoCount > 0;

    public Puzzle() => Reset();

    private static bool Inside(int x, int y) => x >= 0 && y >= 0 && x < Width && y < Height;
    public bool Wall(int x, int y) => !Inside(x, y) || Terrain[y * Width + x] == '#';
    public bool Target(int x, int y) => Inside(x, y) && Terrain[y * Width + x] == '.';
    public int BoxId(int x, int y) => Inside(x, y) ? boxes[y * Width + x] : 0;
    public bool Box(int x, int y) => BoxId(x, y) != 0;

    public void Reset()
    {
        undoCount = Steps = Matched = BoxCount = 0;
        for (int cell = 0; cell < boxes.Length; ++cell)
        {
            if (Terrain[cell] == '@') player = cell;
            boxes[cell] = Terrain[cell] == '$' ? (byte)++BoxCount : (byte)0;
        }
    }

    public void Restart()
    {
        Level = 1;
        Reset();
    }

    public bool Next()
    {
        if (!Won || Complete) return false;
        ++Level;
        Reset();
        return true;
    }

    private void ShiftBox(int from, int to)
    {
        if (Terrain[from] == '.') --Matched;
        if (Terrain[to] == '.') ++Matched;
        boxes[to] = boxes[from];
        boxes[from] = 0;
    }

    public bool Move(int dx, int dy)
    {
        if (Won || Steps == int.MaxValue) return false;
        if (!(dx == 0 && dy is -1 or 1 || dy == 0 && dx is -1 or 1)) return false;
        int x = PlayerX + dx, y = PlayerY + dy;
        if (Wall(x, y)) return false;
        bool push = Box(x, y);
        if (push && (Wall(x + dx, y + dy) || Box(x + dx, y + dy))) return false;

        int offset = dy * Width + dx;
        history[Steps % UndoCapacity] = new Change(offset, push);
        if (undoCount < UndoCapacity) ++undoCount;
        ++Steps;
        player += offset;
        if (push) ShiftBox(player, player + offset);
        return true;
    }

    // Retain the last 256 successful moves. Rejected moves never displace an
    // entry. A new branch after undo overwrites the abandoned change.
    public bool Undo()
    {
        if (!CanUndo) return false;
        --undoCount;
        Change change = history[--Steps % UndoCapacity];
        if (change.Pushed) ShiftBox(player + change.Offset, player);
        player -= change.Offset;
        return true;
    }
}
