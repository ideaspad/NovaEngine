#if !NOVA_PACK_ONLY
#nullable enable

using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text.Json;

internal static partial class Play
{
    internal static void ExerciseAssets(string project, string output) =>
        WithPreview(project, output, preview => Session.ExerciseAssets(preview, Path.GetFullPath(output)));

    internal sealed partial class Session
    {
        internal static void ExerciseAssets(Preview preview, string output)
        {
            const int f6 = 117;
            var session = Guid.NewGuid();
            int pid = Environment.ProcessId;
            var frames = new List<JsonElement>();
            ulong serial = 0;

            CounterInput Send(uint message, int x = 704, int y = 262)
            {
                var input = preview.Active.display.Send(message, x, y);
                if (input.Message != message || input.Injected != 1 || input.Serial != ++serial ||
                    (message == KeyDown ? input.Key != x : input.X != x || input.Y != y))
                    throw new InvalidDataException($"Unexpected asset exercise input {input}");
                return input;
            }

            void Frame(string name, CounterInput? input = null, string? ack = null, uint elapsedUs = 0)
            {
                Paint paint;
                Receipt receipt;
                if (input is { Message: KeyDown, Key: f6 } key)
                {
                    // Reopen already presented the new game or the surviving old
                    // one. A second draw here would hide a bad first frame.
                    (paint, receipt) = preview.Reopen(key, capture: true);
                }
                else
                {
                    if (input is { } value && !preview.Active.Input(preview.Panel, value))
                        throw new IOException("Unexpected close during asset exercise.");
                    (paint, receipt) = preview.Active.DrawFrame(preview.Panel, elapsedUs, capture: true);
                }
                if (receipt.Status != 0 || receipt.Submitted != 1 || receipt.Presented != 1 || receipt.Readback != 1)
                    throw new InvalidDataException($"Missing first-frame evidence for {name}: {receipt}");

                var active = preview.Active;
                var panel = preview.Panel;
                var shop = active.shop;
                var current = active.current;
                var error = ack == null ? null : input?.Key == Reload ? active.reloadFault : preview.Error;
                string[] reads = frames.Count == 0 || input?.Key == f6 ? preview.LastReads :
                                 input?.Key == Reload ? active.loader.Reads : [];
                var caption = active.art.Labels.Single(item => paint.Layout.Rows[(int)item.Row].LocalId == 174);
                var button = paint.Layout.Rows.Single(row => row.LocalId == shop.Right.View.Id);
                var effect = current.Graph.Assets[shop.Right.View.Effect];
                string file = name + ".rgba";
                string sha256 = Program.StoreEvidence(output, file, active.display.Pixels);

                // Freeze the observation before the next input can replace a
                // session, its current layout or the shared readback buffer.
                frames.Add(JsonSerializer.SerializeToElement(new
                {
                    name, file, sha256, receipt, input, ack, revision = current.Digest, hashes = current.Hashes,
                    reads, error = error == null ? null : new { error.Code, error.File, error.Path },
                    game = shop.Snapshot(), active.mode, active.pressed, active.hover, active.feedback, active.live,
                    leftClaimed = shop.Left.Claimed, rightClaimed = shop.Right.Claimed, paint.Left, paint.Right,
                    label = caption.Text, width = button.Bounds.Width,
                    count = effect.GetProperty("emitters")[0].GetProperty("count").GetUInt32(),
                    hits = new[] { panel.Hit(704, 262), panel.Hit(224, 262), panel.Hit(760, 270), panel.Hit(780, 270) },
                    elapsedUs
                }, Evidence));
            }

            void Save(string name, int key = f6)
            {
                string ack = preview.Active.AwaitSave(name, session);
                Frame(name, Send(KeyDown, key, 0), ack);
            }

            Frame("initial");
            Frame("held", Send(Down));
            Save("scene");
            Frame("released", Send(Up));
            Save("sceneBad");
            Save("sceneFixed");
            Save("prefab");
            Save("prefabBad");
            Save("prefabFixed");
            Save("label");
            Save("uiBad");
            Save("uiFixed");
            Save("width");
            Frame("beforeDown", Send(Down));
            Frame("beforeBirth", Send(Up), elapsedUs: 1_000);
            Frame("beforeSample", elapsedUs: 125_000);
            Frame("beforeEnd", elapsedUs: 375_000);
            Save("vfxBad");
            Frame("oldDown", Send(Down, 224));
            Frame("oldBirth", Send(Up, 224), elapsedUs: 1_000);
            Frame("oldEnd", elapsedUs: 500_000);
            Save("vfx");
            Frame("afterDown", Send(Down));
            Frame("afterBirth", Send(Up), elapsedUs: 1_000);
            Frame("afterSample", elapsedUs: 125_000);
            Frame("afterEnd", elapsedUs: 375_000);
            Save("scoped", (int)Reload);
            Save("restored");

            const string reportFile = "assets.json";
            var report = JsonSerializer.SerializeToUtf8Bytes(new
            {
                schema = 1, session, pid, frequency = Stopwatch.Frequency,
                width = Display.Width, height = Display.Height, frames
            }, Evidence);
            string digest = Program.StoreEvidence(output, reportFile, report);
            SendLine(new { phase = "done", session, pid, qpc = Stopwatch.GetTimestamp(), file = reportFile, sha256 = digest });
        }
    }
}
#endif
