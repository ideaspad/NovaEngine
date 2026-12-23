"""Exercise the exported host with actual shader bytes and a recording WASM boundary."""
import hashlib
import json
from pathlib import Path
import runpy
import secrets
import subprocess
import sys
import tempfile
import unittest


HOST = runpy.run_path(str(Path(__file__).with_name("verify.py")))
ROOT = HOST["ROOT"]


class ShaderBootTest(unittest.TestCase):
    def test_boot_rejects_missing_or_corrupt_shader_package(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            project = HOST["host_inputs"](folder / "inputs")
            key = folder / "key.json"
            key.write_text(json.dumps({"keyId": 1, "seedHex": secrets.token_hex(32)}))
            for profile, mode in [(HOST["SOURCE"], "interpreter"), (HOST["STATIC"], "nano-aot")]:
                with self.subTest(mode=mode):
                    out = folder / mode
                    self.run_checked([
                        sys.executable, "-B", str(ROOT / "tools/project_builder/nova_build.py"),
                        "export", "--project", project, "--target", "web", "--profile", profile,
                        "--out", out, "--runtime-mode", "runtime-2d", "--web-script-profile", mode,
                        "--signing-key", key,
                    ], folder)
                    # Drive the executable branch without compiling a game or requiring a GPU.
                    # Only the two execution artifacts are substitutes in this transport test.
                    marker = b"record-init"
                    digest = hashlib.sha256(marker).hexdigest()
                    executable = json.dumps({"sha256": digest, "glueSha256": digest})
                    template = (out / "nova_web_host.js").read_text(encoding="utf-8")
                    self.assertIn("const NOVA_WEB_EXECUTABLE = null;", template)
                    (out / "transport.cjs").write_text(template.replace(
                        "const NOVA_WEB_EXECUTABLE = null;", f"const NOVA_WEB_EXECUTABLE = {executable};"
                    ), encoding="utf-8")
                    self.run_checked(["node", "-"], out, CHECK)

    def run_checked(self, command, cwd, script=None):
        process = subprocess.run(command, cwd=cwd, input=script, capture_output=True,
                                 encoding="utf-8", errors="replace", timeout=90)
        self.assertEqual(process.returncode, 0, process.stdout + process.stderr)


CHECK = r"""
const assert = require('node:assert/strict');
const fs = require('node:fs');
const crypto = require('node:crypto');
const host = require('./transport.cjs');
const base = JSON.parse(fs.readFileSync('build-manifest.json'));
const path = base.prewarmManifest.path;
const json = fs.readFileSync(path);
const bundle = JSON.parse(json).stages[0].bundlePath;
const nvsh = fs.readFileSync(bundle);
const markers = [host.NOVA_WEB_HOST_CONFIG.wasmModule, 'nova_web_runtime2d.js'];
const marker = Buffer.from('record-init');
for (const p of markers) base.artifacts.push({
  path: p, bundleId: 'shell', sizeBytes: marker.length,
  sha256: crypto.createHash('sha256').update(marker).digest('hex')
});
const canvas = {};
globalThis.document = {getElementById: () => canvas};
let calls = 0, oom = false, abi = 'ok', checks = 0;
const live = new Set();
globalThis.createNovaRuntime2D = async () => {
  let top = 8;
  const mod = {
    HEAPU8: new Uint8Array(1024 * 1024),
    lengthBytesUTF8: s => Buffer.byteLength(s),
    stringToUTF8(s, ptr) { this.HEAPU8.set(Buffer.from(s), ptr); },
    _malloc(n) {
      if (abi === 'oom' && live.size === 2) return 0;
      if (oom && n === nvsh.length) return 0;
      if (n === json.length || n === nvsh.length) this.HEAPU8 = this.HEAPU8.slice();
      const p = top; top += n; live.add(p); return p;
    },
    _free(p) { assert.ok(live.delete(p)); },
    _nova_r2d_verify_runtime_abi(...args) {
      ++checks;
      const read = ptr => Buffer.from(this.HEAPU8.subarray(ptr, this.HEAPU8.indexOf(0, ptr))).toString();
      assert.deepEqual(args.map(read), [base.gameId, base.buildId, base.apiSchemaSha256]);
      if (abi === 'throw') throw Error('verification failed');
      return abi === 'reject' ? -4 : 1;
    },
    _nova_r2d_init(...args) {
      assert.equal(args.length, 27);
      const [mp, ml, bp, bl] = args.slice(-4);
      assert.deepEqual(Buffer.from(this.HEAPU8.subarray(mp, mp + ml)), json);
      assert.deepEqual(Buffer.from(this.HEAPU8.subarray(bp, bp + bl)), nvsh);
      calls++;
      return 0;  // Stop before GPU work and verify cleanup on a rejected initialization.
    },
    _nova_r2d_last_error() { return 0; },
    UTF8ToString() { return 'recorded'; }
  };
  if (abi === 'missing') delete mod._nova_r2d_verify_runtime_abi;
  return mod;
};
async function check(expected, change = () => {}, missing, corrupt) {
  const m = structuredClone(base);
  change(m);
  const before = calls, original = canvas.getContext;
  globalThis.fetch = async url => {
    const rel = url.pathname.slice(1);
    if (rel === missing) return new Response(null, {status: 404});
    if (rel === 'build-manifest.json') return new Response(JSON.stringify(m));
    if (markers.includes(rel)) return new Response(marker);
    const bytes = fs.readFileSync(rel);
    if (rel === corrupt) bytes[0] ^= 1;
    return new Response(bytes);
  };
  const result = await host.bootWebHost('https://test.invalid/');
  assert.equal(result.reason, expected, JSON.stringify(result));
  assert.equal(calls - before, expected === 'game_init_failed' ? 1 : 0);
  assert.equal(live.size, 0);
  assert.equal(canvas.getContext, original);
  if (abi === 'reject') assert.equal(result.detail, 'recorded');
  if (abi === 'throw') assert.equal(result.detail, 'verification failed');
}
(async () => {
  for (abi of ['missing', 'oom', 'reject', 'throw']) {
    await check(abi === 'oom' ? 'wasm_oom' : 'runtime_abi_mismatch');
  }
  assert.equal(checks, 2);
  abi = 'ok';
  await check('game_init_failed');
  assert.equal(checks, 3);
  for (const file of [path, bundle]) {
    await check('artifact_unavailable', undefined, file);
    await check('hash_mismatch', undefined, undefined, file);
    const find = m => m.artifacts.find(a => a.path === file);
    await check('invalid_artifact_record', m => m.artifacts.push(find(m)));
    await check('invalid_artifact_record', m => find(m).path += '.other');
    await check('invalid_artifact_record', m => find(m).bundleId = 'bootstrap');
    await check('size_limit_exceeded', m => find(m).sizeBytes = 64 * 1024 * 1024 + 1);
  }
  await check('shader_manifest_mismatch', m => delete m.prewarmManifest);
  await check('shader_manifest_mismatch', m => m.prewarmManifest.schemaVersion = 1);
  await check('shader_manifest_mismatch', m => m.prewarmManifest.backendType = 'GLES3');
  await check('shader_manifest_mismatch', m => m.prewarmManifest.path = '../pso_prewarm.json');
  await check('shader_manifest_mismatch', m => m.prewarmManifest.sha256 = '0'.repeat(64));
  oom = true;
  await check('wasm_oom');
  oom = false;
  await check('game_init_failed');
})().catch(e => { console.error(e); process.exitCode = 1; });
"""


if __name__ == "__main__":
    unittest.main()
