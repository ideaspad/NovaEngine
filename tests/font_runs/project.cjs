// Usage: node tests/font_runs/project.cjs <seven-locale Web export>
// The optional --implicit mode is for a host predating signed graph export.
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const root = path.resolve(process.argv[2]);
const host = require(path.join(root, 'nova_web_host.js'));
const read = file => JSON.parse(fs.readFileSync(path.join(root, file), 'utf8'));
const manifest = read('build-manifest.json');
const bundle = read('content/bootstrap.pak');
const graph = read('content/loc/fallback_graph.json');
assert.equal(host.NOVA_WEB_HOST_CONFIG.buildId, manifest.buildId);
const extras = host.projectLocaleEntries(manifest, bundle, 3);
const configured = ['localeZhHans', 'localeZhHant', 'localeEnUs'].map(key => bundle.deliveryAssets[key].path);
const paths = [...configured, ...extras.map(row => row.entry.path)];
assert.equal(paths.length, 7);
assert.deepEqual(paths.sort(), Object.keys(graph.locales).map(tag => 'content/locales/' + tag + '.csv').sort());
for (const file of paths) {
  const data = fs.readFileSync(path.join(root, file));
  assert.equal(data.length, manifest.artifacts.find(a => a.path === file).sizeBytes);
  assert.ok(new TextDecoder('utf8', {fatal: true}).decode(data).includes('hud.title,'));
}
assert.throws(() => host.projectLocaleEntries(manifest, bundle, 13));
const tampered = structuredClone(bundle);
tampered.deliveryAssets['locale:ko-KR'].path = 'content/locales/ja-JP.csv';
assert.throws(() => host.projectLocaleEntries(manifest, tampered, 3));
const wrongSize = structuredClone(bundle);
++wrongSize.deliveryAssets['locale:fr-FR'].sizeBytes;
assert.throws(() => host.projectLocaleEntries(manifest, wrongSize, 3));
assert.equal(host.projectLocaleEntries(manifest, bundle, 3).length, 4);
const implicit = process.argv[3] === '--implicit';
if (!implicit) {
  const edges = host.projectLocaleFallbacks(bundle.runtime2d);
  assert.deepEqual(edges, graph.fallbackEdges);
  assert.deepEqual(host.projectLocaleFallbacks({}), []);
  for (const invalid of [null, [{}], [{from: 'fr-FR', to: ''}], Array(129).fill(edges[0])]) {
    assert.throws(() => host.projectLocaleFallbacks({localeFallbacks: invalid}));
  }
  assert.deepEqual(host.projectLocaleFallbacks(bundle.runtime2d), edges);
}
console.log(JSON.stringify({build: manifest.buildId, tables: paths, edges: implicit ? 'unverified' : graph.fallbackEdges}));
