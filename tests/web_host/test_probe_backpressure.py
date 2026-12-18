"""Drive the real host result adapter and browser probe with deterministic frame outcomes."""
from pathlib import Path
import subprocess
import unittest


class ProbeBackpressureTest(unittest.TestCase):
    def test_retry_only_busy_without_replaying_a_step(self):
        folder = Path(__file__).resolve().parent
        host = (folder.parents[1] / "templates/web/runtime2d_host.js.tmpl").read_text(encoding="utf8")
        probe = (folder / "probe.html").read_text(encoding="utf8")

        def region(text, start, end):
            pos = text.index(start)
            return text[pos:text.index(end, pos)]

        script = "\n".join((
            "'use strict';",
            region(host, "function finishFrame(", "// This is the only path"),
            region(probe, "function expect(", "async function check("),
            region(probe, "function point(", "function keyboard("),
            region(probe, "async function frameOnce(", "async function pixels("),
            """
const assert = require('node:assert/strict');
let gpuBackpressureFrames = 7, steps, renders, waits, results, mutate;
const mod = {_nova_r2d_last_error: () => 0, UTF8ToString: () => 'sync fault'};
function getSnapshot() {
  const s = {simTick:2, kernelTick:2, worldStateHash:'85c598de2e8dd1c0', surfaceVersion:1,
    webgl2:{isWebGL2:true, glError:0, deviceGeneration:1}, activeActorCount:1,
    primaryActorX:100, uiDrawCommands:results.length ? 0 : 1, gpuBackpressureFrames};
  if (renders) mutate(s);
  return s;
}
const nextFrame = async () => { ++waits; };
const api = {
  step() { ++steps; return finishFrame(results.shift(), 'step'); },
  render() { ++renders; return finishFrame(results.shift(), 'render'); }
};
async function run(codes, change = () => {}) {
  steps = renders = waits = 0;
  results = codes;
  mutate = change;
  const s = await stepOnce();
  point(s, 0);
  assert.equal(s.frameResultCode, 1);
  assert.equal(steps, 1);
  assert.equal(waits, renders + 1);
}
(async () => {
  await run([1]);
  assert.equal(renders, 0);
  await run([2, 2, 1]);
  assert.equal(renders, 2);
  assert.equal(gpuBackpressureFrames, 9);
  assert.equal(getSnapshot().frameResultCode, undefined);
  await assert.rejects(run([3]), /missing output/);
  await assert.rejects(run([2, 3]), /missing output/);
  await assert.rejects(run([2, 0]), /render_failed:sync fault/);
  await assert.rejects(run([1, 1]), /invalid WebGL2 frame/);
  assert.equal(renders, 0);
  await assert.rejects(run(Array(10).fill(2)), /persistent backpressure/);
  assert.equal(steps, 1);
  assert.equal(renders, 8);
  for (const field of ['simTick','kernelTick','worldStateHash','surfaceVersion']) {
    await assert.rejects(run([2, 1], s => s[field] = 99), /changed committed/);
  }
  await assert.rejects(run([2, 1], s => ++s.webgl2.deviceGeneration), /changed committed/);
  await assert.rejects(run([2, 1], s => s.webgl2.glError = 1), /invalid frame state/);
  await assert.rejects(run([2, 1], s => s.awaitingFirstFrame = true), /missing output/);
  await assert.rejects(run([2, 1], s => s.hasFatalError = true), /invalid frame state/);
  assert.equal(finishFrame(2, 'advance', {fetchSnapshot:false}), null);
  assert.equal(finishFrame(1, 'advance', {fetchSnapshot:false}), null);
})().catch(err => { console.error(err); process.exitCode = 1; });
"""))
        subprocess.run(["node", "-"], input=script, text=True, encoding="utf8",
                       check=True, timeout=15)
