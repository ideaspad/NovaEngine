"use strict";
// The capture host only checks signatures. It never creates a signing key.
const { createHash, createPublicKey, verify } = require("node:crypto");
const assert = require("node:assert/strict");
const fs = require("node:fs");

const input = JSON.parse(fs.readFileSync(0, "utf8"));
const der = Buffer.from(input.key, "base64");
const key = createPublicKey({ key: der, type: "spki", format: "der" });
assert.equal(key.asymmetricKeyType, "ec");
assert.equal(key.asymmetricKeyDetails.namedCurve, "prime256v1");
assert.deepEqual(input.packets.map(p => p.version), ["A", "B", "B2", "B3", "B4", "Wrong"]);
for (const { version, manifest, signature } of input.packets) {
    const bytes = Buffer.from(manifest, "base64");
    assert.equal(JSON.parse(bytes).version, version);
    assert.equal(verify("sha256", bytes, { key, dsaEncoding: "ieee-p1363" },
        Buffer.from(signature, "base64")), true, "signature mismatch for " + version);
}
process.stdout.write(createHash("sha256").update(der).digest("hex"));
