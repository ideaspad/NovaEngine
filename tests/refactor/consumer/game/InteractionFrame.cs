#if !NOVA_PACK_ONLY
using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using Nova.Composition;

internal static partial class Play
{
    internal sealed partial class Session
    {
        // Retain the displayed game frame across readback failure and diagnostic
        // views. Only a new game frame may dispatch events or step the players.
        private sealed record SavedFrame(string Name, Paint Paint, PaintQuad[] Commands, object Labels,
                                         object Stars, byte[] Pixels, Receipt Receipt);

        private SavedFrame? savedFrame;
        private bool retryPending;

        private object CaptureFrame(Panel panel, string output, string name, uint elapsedUs = 0,
                                    bool shortReadback = false, bool secondView = false, bool redraw = false)
        {
            long beginQpc = Stopwatch.GetTimestamp();
            bool reuse = shortReadback || secondView || redraw;
            if (redraw != retryPending || (redraw && (shortReadback || secondView)) ||
                (shortReadback && secondView) || (reuse && (elapsedUs != 0 || leftEvent != 0 || rightEvent != 0)))
                throw new InvalidOperationException("Expected an isolated view or a readback retry.");

            ulong sendLeft = leftEvent, sendRight = rightEvent;
            uint deltaUs = (sendLeft | sendRight) != 0 ? 1_000u : elapsedUs;
            var previous = savedFrame;
            Paint paint;
            PaintQuad[] quads;
            string source;
            object labels, stars;
            object? viewport = null;
            if (reuse)
            {
                if (previous == null || dirty)
                    throw new InvalidOperationException("No current game frame to reuse.");
                paint = previous.Paint;
                source = previous.Name;
                labels = previous.Labels;
                stars = previous.Stars;
                quads = previous.Commands;
                if (secondView)
                {
                    var other = SecondView.Compose(quads);
                    quads = other.Quads;
                    viewport = other.Snapshot();
                }
            }
            else
            {
                paint = PrepareFrame(panel, elapsedUs);
                source = name;
                quads = art.Compose(paint, shop, mode, hover, pressed, feedback);
                labels = art.Labels.ToArray();
                stars = art.Stars.ToArray();
            }

            // Display.Draw passes a non-null destination one byte too small
            // on the fault path. Never save pixels from a failed readback.
            var pixels = display.Pixels;
            int capacity = shortReadback ? pixels.Length - 1 : pixels.Length;
            if (pixels.Length != Display.Width * Display.Height * 4 || capacity <= 0)
                throw new InvalidDataException("Unexpected RGBA destination.");
            if (shortReadback || redraw) Array.Fill(pixels, (byte)0x5a);
            Receipt receipt = redraw ? display.Redraw() : display.Draw(quads, shortReadback: shortReadback);
            if (!reuse) FinishFrame(panel, paint, receipt);
            if (receipt.Status != (shortReadback ? 3u : 0u) || receipt.Submitted != 1 || receipt.Presented != 1 ||
                receipt.Readback != (shortReadback ? 0u : 1u) || receipt.Records != quads.Length ||
                receipt.BeginQpc < beginQpc || receipt.EndQpc < receipt.BeginQpc)
                throw new InvalidDataException($"Unexpected display result at {name}: {receipt}");
            if (reuse && (receipt.Device != previous!.Receipt.Device || receipt.Texture != previous.Receipt.Texture ||
                          receipt.Frame <= previous.Receipt.Frame))
                throw new InvalidDataException($"Display changed during {name}: {receipt}");

            string? file = null, sha256 = null;
            if (!shortReadback)
            {
                if (redraw && !pixels.AsSpan().SequenceEqual(previous!.Pixels))
                    throw new InvalidDataException("Retried pixels differ from the original frame.");
                file = name + ".rgba";
                using var target = new FileStream(Path.Combine(output, file), FileMode.CreateNew, FileAccess.Write);
                target.Write(pixels);
                sha256 = Convert.ToHexStringLower(SHA256.HashData(pixels));
            }
            retryPending = shortReadback;
            if (!reuse)
                savedFrame = new SavedFrame(name, paint, quads, labels, stars, pixels.ToArray(), receipt);

            object view = panel.Snapshot(paint);
            return new
            {
                file, sha256, receipt, view, quads, labels, stars, viewport, source,
                deltaUs, leftEvent = sendLeft, rightEvent = sendRight,
                paint.Left, paint.Right, capacity, beginQpc, endQpc = Stopwatch.GetTimestamp()
            };
        }
    }
}
#endif
