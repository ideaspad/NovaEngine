'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { createHash } = require('node:crypto');
const [out, base] = process.argv.slice(2);
const host = require(path.join(out, 'nova_web_host.js'));
const config = host.NOVA_WEB_HOST_CONFIG;
const manifestPath = path.join(out, 'build-manifest.json');
const manifestBytes = fs.readFileSync(manifestPath);
const manifest = JSON.parse(manifestBytes);
const wasmPath = path.join(out, config.wasmModule);
const wasm = fs.readFileSync(wasmPath);
const packPath = path.join(out, 'content/bootstrap.pak');
const pack = fs.readFileSync(packPath);

async function check() {
  assert.equal(host.verifyCapabilityAgreement(manifest).ok, true);
  const dynamic = host.tryLoadDynamicScript(manifest, 'hot_b.das');
  assert.equal(dynamic.loaded, false);
  assert.equal(dynamic.reason, config.webScriptProfile === 'nano-aot'
    ? 'dynamic_script_refused_by_nano_aot_profile' : 'use_window_novaRuntime2D_tryReload');
  async function expectFailure(reason) {
    const status = await host.bootWebHost(base);
    assert.equal(status.ok, false);
    assert.equal(status.reason, reason);
  }
  function changeManifest(update) {
    const changed = structuredClone(manifest);
    update(changed);
    fs.writeFileSync(manifestPath, JSON.stringify(changed));
  }
  await expectFailure('runtime_unavailable');
  fs.writeFileSync(manifestPath, '{');
  await expectFailure('invalid_manifest');
  changeManifest(m => m.buildId += 'x');
  await expectFailure('build_mismatch');
  changeManifest(m => m.gameId += 'x');
  await expectFailure('build_mismatch');
  changeManifest(m => m.runtimeMode = 'invalid');
  await expectFailure('runtime_mode_mismatch');
  changeManifest(m => m.artifacts.find(a => a.path === config.uiRmlPath).sha256 = '0'.repeat(64));
  await expectFailure('asset_manifest_mismatch');
  changeManifest(m => m.capabilityTable.dynamicScriptAllowed = String(config.dynamicScriptAllowed));
  await expectFailure('dynamic_script_capability_mismatch');
  changeManifest(m => m.capabilityTable.programRepresentation = 'DataOnly');
  await expectFailure('program_representation_mismatch');
  changeManifest(m => m.capabilityTable.jitAllowed = true);
  await expectFailure('platform_capability_mismatch');
  changeManifest(m => m.artifacts.push(m.artifacts.find(a => a.path === config.wasmModule)));
  await expectFailure('invalid_artifact_record');
  changeManifest(m => m.subpackages.bootstrap.root = 'other.pak');
  await expectFailure('bootstrap_manifest_mismatch');
  fs.writeFileSync(manifestPath, manifestBytes);
  fs.writeFileSync(packPath, Buffer.alloc(pack.length));
  await expectFailure('hash_mismatch');
  fs.writeFileSync(packPath, pack);
  fs.writeFileSync(wasmPath, wasm.subarray(1));
  await expectFailure('size_mismatch');
  fs.writeFileSync(wasmPath, Buffer.alloc(wasm.length));
  await expectFailure('hash_mismatch');
  changeManifest(m => m.artifacts.find(a => a.path === config.wasmModule).sha256 =
    createHash('sha256').update(Buffer.alloc(wasm.length)).digest('hex'));
  await expectFailure('invalid_wasm');
  fs.writeFileSync(manifestPath, manifestBytes);
  fs.writeFileSync(wasmPath, wasm);
  await expectFailure('runtime_unavailable');
  console.log(config.profile, 'Web package integrity checks and runtime refusal passed');
}

check().catch(error => { console.error(error); process.exitCode = 1; });
