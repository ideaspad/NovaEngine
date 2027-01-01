#nullable enable
using System;
using Desktop;
using Nova.Assets;
using Nova.Gameplay;

namespace Live
{
    // Only Accept publishes a replacement. A skipped receipt leaves the old
    // buttons active and a later Draw cannot accidentally publish that candidate.
    internal sealed class GameView : IDisposable
    {
        private readonly Port game = new();
        private Buttons? active, staged, submitted;
        private bool disposed;

        internal void Stage(string directory, string? pin, string? buildId)
        {
            ObjectDisposedException.ThrowIf(disposed, this);
            staged = submitted = null;
#if NOVA_PACK_ONLY
            if (Buttons.FactoryBuildId() != buildId)
                throw new AssetFault("factory_build_mismatch", "Game.Factory.dll", "/buildId");
#endif
            staged = Buttons.Read(directory, pin, buildId);
        }

        internal object Draw(ref GameFrame frame)
        {
            ObjectDisposedException.ThrowIf(disposed, this);
            var next = staged ?? active ?? throw new InvalidOperationException("Stage Starport before drawing");
            staged = submitted = null;
            game.Stage(next);
            game.Update(ref frame);
            object view = game.Observe(frame, next.Revision);
            submitted = next;
            return view;
        }

        internal void Accept()
        {
            ObjectDisposedException.ThrowIf(disposed, this);
            var next = submitted ?? throw new InvalidOperationException("No pending Starport frame");
            game.Accept(rebind: !ReferenceEquals(active, next));
            active = next;
            submitted = null;
        }

        public void Dispose()
        {
            if (disposed) return;
            disposed = true;
            active = staged = submitted = null;
            game.Stop(default);
        }
    }
}

namespace Desktop
{
    internal sealed partial class Port
    {
        internal object Observe(GameFrame frame, string revision)
        {
            uint clicked = 0;
            int clicks = 0;
            bool consumed = false;
            for (int i = 0; i < frame.EdgeCount; ++i)
            {
                consumed |= ui.Consumed(i);
                uint id = ui.ClickedButton(i);
                if (id == 0) continue;
                clicked = id;
                ++clicks;
            }
            float scale = MathF.Min(frame.Width / 1080f, frame.Height / 1800f);
            return new
            {
                revision, chinese, launched, height, placement = Drawn.Placement,
                width = Drawn.Width, pixelWidth = Drawn.Width * scale, clicked, held = Holding,
                clicks, consumed, state = Drawn.State, layer = Drawn.Layer,
                file = Drawn.File, path = Drawn.Path
            };
        }
    }
}
