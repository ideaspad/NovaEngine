import assert from "node:assert/strict"
import fs from "node:fs"
import os from "node:os"
import path from "node:path"
import test from "node:test"
import { buildTrusted, describe, locate, proposeDropImage, verifyDropImage } from "./compile.mjs"

const example = fs.readFileSync(new URL("./example.tsx", import.meta.url), "utf8")
const right = "c300000000000021/2"
const read = (dir, file) => JSON.parse(fs.readFileSync(path.join(dir, file), "utf8"))

function project(t, source = example) {
    const dir = fs.mkdtempDisposableSync(path.join(os.tmpdir(), "nova-authoring-test-"))
    t.after(() => dir.remove())
    const entry = path.join(dir.path, "case.tsx")
    const out = path.join(dir.path, "generated")
    fs.writeFileSync(entry, source)
    return { entry, out, build: () => buildTrusted(entry, out), edit: () => proposeDropImage(entry, out, right) }
}

test("the tag catalog uses exported declarations, runtime limits and portable names", () => {
    assert.deepEqual(describe().tags.sort(), ["Burst", "Button", "Instance", "Prefab", "Scene", "Sprite"])
    const instance = describe("Instance")
    assert.equal(instance.fields.find(p => p.name === "image").optional, true)
    assert.equal(instance.fields.find(p => p.name === "prefab").type, "Element")
    assert.match(describe("Button").fields.find(p => p.name === "enabled").type, /canClaim/)
    assert.deepEqual(describe("Burst").fields.find(p => p.name === "count").integerRange, [1, 127])
    assert.throws(() => describe("Unknown"), { code: "unknown_tag" })
})

test("fresh roots yield equal bytes and all sites begin at an actual tag", t => {
    const a = project(t, "// 中文 🎮\n" + example)
    const b = project(t, "// 中文 🎮\n" + example)
    assert.deepEqual(a.build(), b.build())
    const source = fs.readFileSync(a.entry, "utf8")
    const sites = Object.values(read(a.out, "origins.json").sites)
    assert.equal(sites.length, 7)
    assert.match(locate(a.entry, a.out, "reward/claim").snippet, /^<Button /)
    assert.throws(() => locate(a.entry, a.out, "reward/other"), { code: "unknown_identity" })
    for (const site of sites) {
        assert.ok(source.slice(site.start, site.end).startsWith("<" + site.kind + " "))
        assert.equal(source.split("\n")[site.line - 1][site.column - 1], "<")
    }
    assert.throws(a.build, { code: "output_exists" })
})

test("placement edit keeps the shared template, first instance and reward intact", t => {
    const a = project(t)
    const before = a.build()
    const proposal = a.edit()
    assert.equal(proposal.candidate, example.replace(' image={blade("8")}', ""))
    assert.equal(fs.readFileSync(a.entry, "utf8"), example)
    const b = project(t, proposal.candidate)
    const after = b.build()
    assert.equal(verifyDropImage(a.entry, a.out, right, b.out).status, "verified_data_diff")
    for (const name of ["preview.json", "reward.json"]) assert.equal(before[name], after[name])
    const expected = read(a.out, "main.json")
    delete expected.nodes[1].image
    assert.deepEqual(read(b.out, "main.json"), expected)
    assert.throws(b.edit, { code: "unsafe_edit" })
    assert.throws(() => proposeDropImage(a.entry, a.out, "c300000000000022/1"), { code: "not_instance" })
})

test("expression side effects outside the target are detected after rebuilding", t => {
    const a = project(t, example.replace("const room", "let rays = 2\nconst room")
        .replace('blade("8")', 'blade(String(5 + ++rays))').replace("4 * starsPerRay", "4 * rays"))
    a.build()
    const b = project(t, a.edit().candidate)
    b.build()
    assert.equal(read(a.out, "reward.json").effect.count, 12)
    assert.equal(read(b.out, "reward.json").effect.count, 8)
    assert.throws(() => verifyDropImage(a.entry, a.out, right, b.out), { code: "unexpected_diff" })
})

test("a sparse array cannot produce null rows", t => {
    const a = project(t, example.replace(/<Instance [^\n]+\n\s*<Instance [^\n]+/,
        "{new Array<typeof card>(1)}"))
    assert.throws(a.build, { code: "child_kind" })
})

test("stale source or generated data cannot drive an edit", t => {
    const a = project(t)
    a.build()
    fs.appendFileSync(a.entry, "\n")
    assert.throws(a.edit, { code: "source_changed" })
    fs.writeFileSync(a.entry, example)
    fs.appendFileSync(path.join(a.out, "preview.json"), "\n")
    assert.throws(a.edit, { code: "output_changed" })
})

test("two generated identities at a single site cannot be edited independently", t => {
    const a = project(t, example.replace(/<Instance [^\n]+\n\s*<Instance [^\n]+/,
        '{["1", "2"].map(id => <Instance localId={id} prefab={card} image={blade("8")} />)}'))
    a.build()
    assert.deepEqual(read(a.out, "main.json").nodes.map(n => n.localId), ["1", "2"])
    assert.equal(locate(a.entry, a.out, right).identitiesAtSite, 2)
    assert.throws(a.edit, { code: "shared_site" })
})

for (const [from, to, code] of [
    ['localId="2"', 'localId="1"', "duplicate_identity"],
    ['localId="2"', 'localId="18446744073709551616"', "local_id"],
    ['assetKey="unit/main"', 'assetKey="unit/preview"', "duplicate_key"],
    ['starsPerRay = 3', 'starsPerRay = 32', "range"],
    ['enabled={read', 'enabled={!read', /^TS/],
    ['action="claim"', 'action={() => 1}', /^TS/],
    ['assetKey="unit/main"', 'key="unit/main"', /^TS/],
    ['prefab={card} image=', 'prefab={card} {...{ typo: true }} image=', "unknown_field"]
]) {
    test("reject " + to + " before publication", t => {
        const a = project(t, example.replace(from, to))
        assert.throws(a.build, { code })
        assert.equal(fs.existsSync(a.out), false)
    })
}
