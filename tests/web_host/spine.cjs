'use strict';
// Exercise the real Web loader with fully mirrored bootstrap/profile fields.
// The generated WASM independently checks the linked vendor and mount result.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const path = require('node:path');
const { createHash, webcrypto } = require('node:crypto');
const template = fs.readFileSync(path.join(__dirname, '../../templates/web/runtime2d_host.js.tmpl'), 'utf8');

function render(enabled, required, official) {
  const cfg = {
    GPU_BACKEND: 'WebGL2', DYNAMIC_SCRIPT_ALLOWED: '0',
    PRESENTATION_SPINE_ENABLED: String(+enabled),
    PRESENTATION_SPINE_REQUIRED: String(+required),
    PRESENTATION_SPINE_OFFICIAL: String(+official),
  };
  const js = template.replace(/\{\{([A-Z0-9_]+)\}\}/g, (_, key) => cfg[key] ?? '');
  const sandbox = { module: { exports: {} }, TextEncoder, TextDecoder, crypto: webcrypto };
  vm.runInNewContext(js, sandbox);
  return sandbox.module.exports;
}

async function run() {
  const official = render(true, true, true);
  const disabled = render(false, false, false);
  const admitted = render(true, false, true);
  const optional = render(true, false, false);
  const unapproved = render(true, true, false);
  const catalog = { spineEnabled: true, explicitEmpty: false, meta: { recordCount: 1 } };
  function request(host, { spine = {}, features = {}, cat = catalog, noFeatures, noProfile } = {}) {
    const s = { enabled: true, required: true, runtimeVersion: '4.2.43', runtimeMode: 'OfficialSpineCpp42',
      officialVendorAdmitted: true, claimOfficialVendorV15Pass: false, ...spine };
    const m = { target: 'web', profile: 'release-2d-web-static' };
    const profile = { ...m, schemaVersion: 1, profileTier: 'enhanced', gpuBackend: 'WebGL2',
      compute: { enabled: false, requestedMode: 'CpuOnly' }, spine: s };
    profile.summarySha256 = createHash('sha256').update(host.canonicalJsonString(profile)).digest('hex');
    if (!noProfile) m.presentationProfile = profile;
    if (!noFeatures) m.presentationFeatures = { spineEnabled: s.enabled, computeEnabled: false,
      spineRuntimeMode: s.runtimeMode, officialSpineVendorAdmitted: s.officialVendorAdmitted, ...features };
    return host.readPresentationProfile(m, structuredClone(m), cat);
  }
  assert.equal((await request(official)).spineRequired, true);
  assert.equal((await request(admitted, { spine: { required: false } })).spineRequired, false);
  const mock = { officialVendorAdmitted: false, runtimeMode: 'MockPrivateBridge' };
  assert.equal((await request(optional, { spine: { ...mock, required: false } })).spineRuntimeMode, 'MockPrivateBridge');
  assert.equal((await disabled.readPresentationProfile({}, {}, null)).spineEnabled, false);
  for (const [host, args, code] of [
    [official, { cat: null }, 'spine_unavailable'],
    [official, { cat: { ...catalog, explicitEmpty: true } }, 'spine_unavailable'],
    [official, { cat: { ...catalog, spineEnabled: false } }, 'spine_unavailable'],
    [official, { cat: { ...catalog, meta: { recordCount: 0 } } }, 'spine_unavailable'],
    [official, { noFeatures: true }, 'spine_unavailable'],
    [official, { noProfile: true }, 'presentation_features_mismatch'],
    [official, { spine: { required: 'false' } }, 'invalid_presentation_profile'],
    [official, { spine: { officialVendorAdmitted: 1 } }, 'invalid_presentation_profile'],
    [official, { spine: { runtimeVersion: '4.1.99' } }, 'presentation_profile_mismatch'],
    [official, { spine: { runtimeMode: 'MockPrivateBridge' }, features: { spineRuntimeMode: 'OfficialSpineCpp42' } }, 'presentation_profile_mismatch'],
    [official, { spine: { claimOfficialVendorV15Pass: true } }, 'spine_vendor_spoof'],
    [official, { features: { officialSpineVendorAdmitted: false } }, 'presentation_features_mismatch'],
    [official, { features: { spineRuntimeMode: 'MockPrivateBridge' } }, 'presentation_features_mismatch'],
    [official, { spine: { required: false } }, 'presentation_features_mismatch'],
    [official, { spine: { ...mock, required: false } }, 'presentation_features_mismatch'],
    [unapproved, { spine: mock }, 'spine_unavailable'],
    [admitted, { spine: { required: false }, cat: null }, 'spine_unavailable'],
    [disabled, {}, 'presentation_features_mismatch'],
    [optional, {}, 'presentation_features_mismatch'],
  ]) {
    await assert.rejects(() => request(host, args), e => e.reason === code, JSON.stringify(args));
  }
  await assert.rejects(() => official.readPresentationProfile({}, {}, null),
                       e => e.reason === 'presentation_features_mismatch');
}
if (require.main === module) run().catch(err => { console.error(err); process.exitCode = 1; });
module.exports = { render, run };
