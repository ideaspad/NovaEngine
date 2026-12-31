#if !NOVA_PACK_ONLY
#nullable enable

using System;
using System.Collections.Generic;
using System.IO;
using System.Security.Cryptography;
using System.Text.Json;
using Nova.Assets;

// Visible play and window-directed replay use the same published hit test, action
// binding, scene, clock deltas and draw list. Only replay requests GPU readback.
internal static partial class Play
{
    private const uint KeyDown = 256, Move = 512, Down = 513, Up = 514;
    private const uint Escape = 27, Reset = 82, Reload = 116;

    internal static void Run(string project, string? output = null)
    {
        WithPreview(project, output, preview =>
        {
            if (output == null) preview.Interact();
            else preview.Active.Replay(preview.Panel, Path.GetFullPath(output));
        });
    }

    private static void WithSession(string project, string? output, Action<Session, Panel> run) =>
        WithPreview(project, output, preview => run(preview.Active, preview.Panel));

    private static void WithPreview(string project, string? output, Action<Session.Preview> run)
    {
        if (output != null)
        {
            output = Path.GetFullPath(output);
            if (Path.Exists(output)) throw new IOException($"Expected a new directory at {output}.");
            Directory.CreateDirectory(output);
        }

        var loader = new PreviewLoader(project);
        var initial = loader.Prepare();
        using var display = new Display(output == null);
        using var preview = new Session.Preview(project, display, loader, initial);
        run(preview);
    }

    internal sealed partial class Session : IDisposable
    {
        private readonly Showcase art = new();
        private readonly PreviewLoader loader;
        private readonly Shop shop;
        private readonly Display display;
        private PreviewSnapshot current;
        private PngSource image;
        private AssetFault? reloadFault;
        private ulong hover, pressed, leftEvent, rightEvent, lastRequest;
        private uint live;
        private int mode = 3;
        private string feedback = "";
        private bool dirty = true;
        private bool deferResponses;

        private readonly Panel surface;

        private Session(PreviewLoader loader, PreviewSnapshot initial, Display display)
        {
            this.loader = loader;
            this.display = display;
            current = initial;
            image = PngSource.Capture(initial, 0xc300000000000012UL, 7);
            shop = new Shop(initial.Graph, Cards.Catalog(initial.Read), () => loader.Verify(initial));
            try { surface = new Panel(Claim); }
            catch
            {
                shop.Dispose();
                throw;
            }
        }

        public void Dispose()
        {
            try { surface.Dispose(); }
            finally { shop.Dispose(); }
        }

        internal void Claim(ulong id)
        {
            ulong request = shop.Request(checked((uint)id));
            if (request == 0) return;
            lastRequest = request;
            if (deferResponses)
            {
                feedback = "正在领取，请稍候";
                hover = 0;
            }
            else Respond(request, mode == 3);
        }

        // A late or repeated reply traverses the same business guard but must
        // not alter feedback, consume another card's request or replay its stars.
        private bool Respond(ulong request, bool accepted)
        {
            bool left = request != 0 && request == shop.Left.RequestId;
            bool right = request != 0 && request == shop.Right.RequestId;
            bool granted = shop.Resolve(request, accepted);
            if (!left && !right) return false;
            art.Resolved(left ? shop.Left : shop.Right, granted);
            dirty = true;
            if (!granted)
            {
                feedback = "领取失败，点击卡片可重试";
                return false;
            }
            if (left) leftEvent = request;
            else rightEvent = request;
            feedback = shop.Grants == 2 ? "两份奖励都已领取，按 R 再玩一次" : "领取成功，再选另一张卡吧";
            return true;
        }

        private void Refresh()
        {
            reloadFault = null;
            try
            {
                var next = loader.Prepare(current, Cards.SceneRoot);
                var pending = shop.Prepare(next.Graph, Cards.Catalog(next.Read), () => loader.Verify(next));
                var nextImage = image;
                if (next.Hashes[image.Path] != image.Digest ||
                    next.Hashes[image.Path + ".meta"] != image.MetaDigest)
                {
                    nextImage = PngSource.Capture(next, image.Guid, image.LocalId);
                    display.Stage(nextImage);
                }
                shop.Publish(pending);
                // The same Card instances survive F5, including their last
                // responses. A rejected reload must leave those untouched too.
                current = next;
                image = nextImage;
                feedback = "已重载工程，领取进度已保留";
            }
            catch (AssetFault error)
            {
                display.Discard();
                reloadFault = error;
                if (!deferResponses) Console.Error.WriteLine(error);
                feedback = "重载失败，继续使用原画面";
            }
        }

        private void ChangeMode(Panel panel, int selected)
        {
            mode = selected;
            shop.Reset();
            art.ResetResponses();
            shop.SetEnabled(shop.Left.View.Id, mode != 1);
            shop.SetEnabled(shop.Right.View.Id, mode != 1);
            leftEvent = rightEvent = lastRequest = live = 0;
            panel.ResetEffects();
            feedback = "";
        }

        // A capture belongs to one published button. Losing the window or
        // replacing the data invalidates it, even if the same ID later returns.
        private bool Input(Panel panel, CounterInput input)
        {
            switch (input.Message)
            {
                case 16: return false; // WM_CLOSE
                case 15: dirty = true; break; // WM_PAINT
                case 8: case 533: case 675: // focus, capture, mouse leave
                    dirty |= (hover | pressed) != 0;
                    hover = pressed = 0;
                    break;
                case KeyDown:
                    if (input.Key == Escape) return false;
                    if (input.Key is >= 49 and <= 51) ChangeMode(panel, (int)input.Key - 48);
                    else if (input.Key == Reset) ChangeMode(panel, mode);
                    else if (input.Key == Reload) Refresh();
                    else break;
                    pressed = hover = 0;
                    dirty = true;
                    break;
                case Move: case Down: case Up:
                    ulong hit = panel.Hit(input.X, input.Y);
                    if ((hit == shop.Left.View.Id && !shop.Left.Available) ||
                        (hit == shop.Right.View.Id && !shop.Right.Available)) hit = 0;
                    dirty |= hover != hit;
                    hover = hit;
                    if (input.Message == Down)
                    {
                        pressed = hit;
                        dirty = true;
                    }
                    if (input.Message == Up)
                    {
                        if (pressed != 0 && pressed == hit)
                        {
                            if (!panel.InvokeAt(input.X, input.Y))
                                throw new InvalidDataException("Published button lost its action.");
                            if ((leftEvent | rightEvent) != 0) hover = 0;
                        }
                        else if (pressed != 0) feedback = "已取消领取";
                        pressed = 0;
                        dirty = true;
                    }
                    break;
            }
            return true;
        }

        private Paint PrepareFrame(Panel panel, uint elapsedUs)
        {
            uint step = (leftEvent | rightEvent) != 0 ? 1_000u : elapsedUs;
            return panel.Prepare(current.Graph, shop, deltaUs: step,
                leftEvent: leftEvent, rightEvent: rightEvent,
                leftEnabled: shop.Left.Available, rightEnabled: shop.Right.Available);
        }

        private void FinishFrame(Panel panel, Paint paint, Receipt receipt)
        {
            panel.Present(paint, receipt.Presented == 1);
            leftEvent = rightEvent = 0;
            live = paint.Left.Report.Live + paint.Right.Report.Live;
            dirty = false;
        }

        private static void CheckDraw(Receipt receipt, int records, bool capture)
        {
            if (receipt.Status != 0 || receipt.Submitted != 1 || receipt.Presented != 1 ||
                receipt.Records != records || (capture && receipt.Readback != 1))
                throw new InvalidOperationException($"Unexpected play receipt {receipt}");
        }

        private (Paint Paint, Receipt Receipt) DrawFrame(Panel panel, uint elapsedUs, bool capture)
        {
            var paint = PrepareFrame(panel, elapsedUs);
            var commands = art.Compose(paint, shop, mode, hover, pressed, feedback);
            var receipt = display.Draw(commands, capture);
            FinishFrame(panel, paint, receipt);
            CheckDraw(receipt, commands.Length, capture);
            return (paint, receipt);
        }

        private Receipt Draw(Panel panel, uint elapsedUs, bool capture) =>
            DrawFrame(panel, elapsedUs, capture).Receipt;

        internal void Replay(Panel panel, string output)
        {
            const int x = 704, y = 262;
            var inputs = new List<CounterInput>();
            var frames = new List<object>();

            void Send(uint message, int a = x, int b = y)
            {
                var input = display.Send(message, a, b);
                if (input.Message != message || input.Injected != 1 ||
                    input.Serial != (ulong)inputs.Count + 1 ||
                    (message == KeyDown ? input.Key != a : input.X != a || input.Y != b))
                    throw new InvalidDataException($"Wrong window input {input}");
                inputs.Add(input);
                if (!Input(panel, input)) throw new InvalidOperationException("Unexpected close");
            }
            void Save(string name, uint elapsed = 0)
            {
                var receipt = Draw(panel, elapsed, true);
                string file = name + ".rgba";
                using var target = new FileStream(Path.Combine(output, file), FileMode.CreateNew, FileAccess.Write);
                target.Write(display.Pixels);
                frames.Add(new
                {
                    name, file, receipt, mode, hover, pressed, live, feedback,
                    shop.Requests, shop.Grants, shop.Bursts, game = shop.Snapshot(),
                    revision = current.Digest, inputCount = inputs.Count,
                    sha256 = Convert.ToHexStringLower(SHA256.HashData(display.Pixels))
                });
            }
            void TryClaim(int key)
            {
                Send(KeyDown, key, 0);
                Draw(panel, 0, false);
                Send(Down);
                Draw(panel, 0, false);
                Send(Up);
            }

            Save("initial");
            Send(Move);
            Save("hover");
            Send(Down);
            Save("pressed");
            Send(Up, 420, 200);
            Save("cancelled");
            TryClaim(49);
            Save("disabled");
            TryClaim(50);
            Save("denied");
            TryClaim(51);
            Draw(panel, 0, false); // Birth precedes the sampled 125 ms exposure.
            Save("success", 125_000);
            Save("expired", 375_000);
            Send(KeyDown, (int)Reset, 0);
            Save("reset");
            Send(KeyDown, (int)Reload, 0);
            Save("reloaded");
            using var report = new FileStream(Path.Combine(output, "play.json"), FileMode.CreateNew, FileAccess.Write);
            JsonSerializer.Serialize(report, new
            {
                schema = 1, session = Guid.NewGuid(), pid = Environment.ProcessId,
                width = Display.Width, height = Display.Height, inputs, frames
            }, new JsonSerializerOptions { PropertyNamingPolicy = JsonNamingPolicy.CamelCase, IncludeFields = true });
        }
    }
}
#endif
