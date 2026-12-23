// Run the public Web host against two existing compiled runtime-2d packages.
// node tests/web_host/verify_compiled_abi.cjs SOURCE_DIR NANO_DIR
// No GPU is used. The positive control stops immediately after the real ABI
// check, before session allocation. A browser run still owns playable startup.
'use strict';
const fs = require('node:fs');
const path = require('node:path');
const assert = require('node:assert/strict');

async function load(dir, profile) {
  const root = path.resolve(dir);
  const host = require(path.join(root, 'nova_web_host.js'));
  const manifest = JSON.parse(fs.readFileSync(path.join(root, 'build-manifest.json')));
  assert.equal(manifest.webScriptProfile, profile);
  assert.ok(host.verifyCapabilityAgreement(manifest).ok);
  const wasmBytes = fs.readFileSync(path.join(root, host.NOVA_WEB_HOST_CONFIG.wasmModule));
  const factory = require(path.join(root, 'nova_web_runtime2d.js'));
  const mod = await factory({ wasmBinary: wasmBytes });
  return { host, manifest, wasmBytes, mod };
}

async function exercise(pkg) {
  const { host, manifest, mod, wasmBytes } = pkg;
  const boot = host.startRuntime2D;
  const original = () => { throw Error('ABI verification must not request a canvas context'); };
  const canvas = { getContext: original };
  globalThis.document = { getElementById: id => id === 'nova-canvas' ? canvas : null };
  const scenarios = [
    ['game', -2], ['build', -3], ['schema', -4], ['empty-schema', -4], ['retry', 1],
  ];
  const results = [];
  for (const [name, expected] of scenarios) {
    const ctrl = new AbortController();
    const live = new Set();
    let code, calls = 0, inits = 0;
    const view = Object.create(mod);
    // Record the exact arguments crossing the public host boundary. Vary only
    // one input in WASM scratch memory to exercise the compiled comparison.
    view._malloc = n => {
      const p = mod._malloc(n);
      if (p) live.add(p);
      return p;
    };
    view._free = p => { assert.ok(live.delete(p)); mod._free(p); };
    view._nova_r2d_init = () => { ++inits; throw Error('unexpected initialization'); };
    view._nova_r2d_verify_runtime_abi = (...ptrs) => {
      ++calls;
      assert.deepEqual(ptrs.map(p => mod.UTF8ToString(p)),
                       [manifest.gameId, manifest.buildId, manifest.apiSchemaSha256]);
      const index = ['game', 'build', 'schema', 'empty-schema'].indexOf(name);
      if (index >= 0) {
        const p = ptrs[Math.min(index, 2)];
        const first = mod.HEAPU8[p];
        mod.HEAPU8[p] = index === 3 ? 0 : first === 97 ? 98 : 97;
      }
      code = mod._nova_r2d_verify_runtime_abi(...ptrs);
      if (code === 1) ctrl.abort();
      return code;
    };
    globalThis.createNovaRuntime2D = async () => view;
    const result = await boot({ manifest, wasmBytes, signal: ctrl.signal });
    assert.equal(calls, 1);
    assert.equal(code, expected);
    assert.equal(result.reason, expected === 1 ? 'load_timeout' : 'runtime_abi_mismatch');
    if (expected !== 1) assert.equal(result.detail, mod.UTF8ToString(mod._nova_r2d_last_error()));
    assert.equal(live.size, 0);
    assert.equal(canvas.getContext, original);
    assert.equal(inits, 0);
    assert.equal(globalThis.__novaRuntime2D, undefined);
    assert.equal(JSON.parse(mod.UTF8ToString(mod._nova_r2d_snapshot_json())).initialized, false);
    results.push({ name, code, reason: result.reason, detail: result.detail });
  }
  delete globalThis.createNovaRuntime2D;
  delete globalThis.document;
  const shutdown = JSON.parse(mod.UTF8ToString(mod._nova_r2d_shutdown()));
  assert.deepEqual(shutdown.heap, {activeCount: 0, activeBytes: 0, invalidDeallocations: 0});
  return { profile: manifest.webScriptProfile, build: manifest.buildId, results, shutdown };
}

(async () => {
  const source = await exercise(await load(process.argv[2], 'interpreter'));
  const nano = await exercise(await load(process.argv[3], 'nano-aot'));
  console.log(JSON.stringify({ passed: true, source, nano }, null, 2));
})().catch(err => { console.error(err); process.exitCode = 1; });
