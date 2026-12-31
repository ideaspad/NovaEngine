using Nova.Gameplay;

namespace PreviewSample;

internal sealed partial class PreviewBurst
{
    // Centre the first ring in the lower half of each 64px button. At 125ms
    // all particles clear the opaque sword, including tag 3001 on card A.
    // Drawing never steps the pool. Return only the rows that fit this view.
    internal int Draw(ref GameFrame frame, uint firstTag) =>
        pool.Draw(ref frame, firstTag, offsetY: 16f);
}
