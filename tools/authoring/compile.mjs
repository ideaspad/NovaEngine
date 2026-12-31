// RFC-0022. Only run reviewed project code. This experiment is not a sandbox.
import { createHash } from "node:crypto"
import { spawnSync } from "node:child_process"
import fs from "node:fs"
import { createRequire } from "node:module"
import os from "node:os"
import path from "node:path"
import { fileURLToPath, pathToFileURL } from "node:url"
import { isDeepStrictEqual } from "node:util"
import ts from "typescript"

const tool = fileURLToPath(import.meta.url)
const digest = data => createHash("sha256").update(data).digest("hex")
const fail = (code, field) => { throw Object.assign(new Error(field), { code }) }

const limits = {
    Button: { x: [0, 4096], y: [0, 4096], width: [2, 2048], height: [2, 2048] },
    Burst: { count: [1, 127], lifetimeMs: [1, 10000] }
}

// Inspect the authoring SDK without executing it or loading a project.
export function describe(kind) {
    const file = path.join(path.dirname(tool), "nova", "index.ts")
    const program = ts.createProgram([file], { strict: true, types: [], lib: ["lib.es2022.d.ts"] })
    const checker = program.getTypeChecker()
    const sdk = program.getSourceFile(file)
    const exports = checker.getExportsOfModule(checker.getSymbolAtLocation(sdk))
    const tags = exports.filter(s => {
        const init = s.valueDeclaration?.initializer
        return init && ts.isCallExpression(init) && init.expression.getText() === "tag"
    })
    if (!kind) return { scope: "RFC-0022", tags: tags.map(s => s.name) }
    const tag = tags.find(s => s.name === kind)
    if (!tag) fail("unknown_tag", kind)
    const signature = checker.getTypeOfSymbolAtLocation(tag, sdk).getCallSignatures()[0]
    const props = checker.getTypeOfSymbolAtLocation(signature.parameters[0], sdk)
    const fields = props.getProperties().map(p => {
        const type = checker.getTypeOfSymbolAtLocation(p, sdk)
        const format = ts.TypeFormatFlags.NoTruncation |
            (type.aliasSymbol?.name === "Gate" ? ts.TypeFormatFlags.InTypeAlias : 0)
        return { name: p.name, optional: Boolean(p.flags & ts.SymbolFlags.Optional),
            type: checker.typeToString(type, sdk, format), integerRange: limits[kind]?.[p.name] }
    })
    return { kind, summary: ts.displayPartsToString(tag.getDocumentationComment(checker)), fields }
}

function compileModule(work, src, name) {
    const file = path.join(work, "input.tsx")
    fs.writeFileSync(file, src)
    fs.writeFileSync(path.join(work, "package.json"), '{"type":"commonjs"}')
    fs.cpSync(path.join(path.dirname(tool), "nova"), path.join(work, "nova"), { recursive: true })
    const program = ts.createProgram([file], {
        strict: true, noEmitOnError: true, types: [], lib: ["lib.es2022.d.ts"],
        target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.CommonJS,
        jsx: ts.JsxEmit.ReactJSXDev, jsxImportSource: "./nova"
    })
    const result = program.emit()
    if (result.emitSkipped || result.diagnostics.length) {
        const diagnostic = result.diagnostics[0]
        const site = diagnostic.file?.getLineAndCharacterOfPosition(diagnostic.start ?? 0)
        const prefix = site ? (diagnostic.file.fileName === file ? name : path.basename(diagnostic.file.fileName)) + ":" +
            (site.line + 1) + ":" + (site.character + 1) + " " : ""
        fail("TS" + diagnostic.code, prefix + ts.flattenDiagnosticMessageText(diagnostic.messageText, "\n"))
    }
    return createRequire(import.meta.url)(path.join(work, "input.js")).default
}

function properties(obj, allowed, location) {
    if (!obj || Object.getPrototypeOf(obj) !== Object.prototype) fail("record", location)
    for (const name of Object.keys(obj)) {
        if (!allowed.includes(name)) fail("unknown_field", location + "." + name)
    }
}

function localId(value, location) {
    if (typeof value !== "string" || !/^[1-9][0-9]{0,19}$/.test(value) ||
        BigInt(value) > 18446744073709551615n) fail("local_id", location)
    return value
}

function key(value, location) {
    if (typeof value !== "string" || !/^[a-z0-9_-]+(?:\/[a-z0-9_-]+)*$/.test(value)) {
        fail("resource_key", location)
    }
    return value
}

function slice(image, location) {
    properties(image, ["key", "localId"], location)
    return { key: key(image.key, location), localId: localId(image.localId, location) }
}

// JSX dev locations can point to whitespace before the tag. Resolve them to
// actual tokens so that edits never rely on line numbers or a text search.
function indexTags(bytes) {
    const file = ts.createSourceFile("input.tsx", bytes.toString("utf8"), ts.ScriptTarget.ES2022, true)
    const tags = new Map()
    function visit(node) {
        if (ts.isJsxSelfClosingElement(node) || ts.isJsxElement(node)) {
            const start = node.getStart(file)
            const { line, character } = file.getLineAndCharacterOfPosition(start)
            const tag = ts.isJsxElement(node) ? node.openingElement : node
            const value = { tag, site: { line: line + 1, column: character + 1, start, end: tag.end } }
            for (const pos of [node.pos, start]) {
                const where = file.getLineAndCharacterOfPosition(pos)
                tags.set([where.line + 1, where.character + 1].join(":"), value)
            }
        }
        ts.forEachChild(node, visit)
    }
    visit(file)
    return tags
}

function lower(elements, source, bytes) {
    const sites = new Map()
    const tags = indexTags(bytes)
    function record(id, element) {
        const site = element.site
        if (sites.has(id)) fail("duplicate_identity", id)
        if (!site || !Number.isInteger(site.lineNumber) || !Number.isInteger(site.columnNumber)) {
            fail("missing_site", id)
        }
        const tag = tags.get(site.lineNumber + ":" + site.columnNumber)
        if (!tag || tag.tag.tagName.getText() !== element.kind) fail("ambiguous_site", id)
        sites.set(id, { kind: element.kind, ...tag.site })
    }

    const expected = ["Scene", "Prefab", "Button", "Burst"]
    if (!Array.isArray(elements) || elements.length !== expected.length ||
        expected.some(kind => !elements.some(el => el?.kind === kind))) fail("bundle_shape", expected.join(","))
    const [scene, prefab, button, burst] = expected.map(kind => elements.find(el => el.kind === kind))

    // V05 represents the scene's static placements as a root Prefab. No runtime
    // Scene state or reference to a JS function crosses this boundary.
    function document(root, childKind) {
        const { guid, assetKey: resource, children } = root.props
        properties(root.props, ["guid", "assetKey", "children"], root.kind)
        if (typeof guid !== "string" || !/^[0-9a-f]{16}$/.test(guid) || /^0+$/.test(guid)) {
            fail("asset_guid", root.kind)
        }
        record(guid, root)
        const rows = Array.isArray(children) ? children : [children]
        if (!rows.length || rows.length > 1024) fail("node_count", guid)
        const nodes = Array.from(rows, child => {
            if (child?.kind !== childKind) fail("child_kind", guid)
            const attrs = child.props
            const id = localId(attrs.localId, guid)
            const address = guid + "/" + id
            record(address, child)
            if (childKind === "Sprite") {
                properties(attrs, ["localId", "image"], address)
                return { localId: id, image: slice(attrs.image, address) }
            }
            properties(attrs, ["localId", "prefab", "image"], address)
            if (attrs.prefab !== prefab) fail("unregistered_prefab", address)
            const node = { localId: id, prefab: { guid: prefab.props.guid } }
            if (attrs.image !== undefined) node.image = slice(attrs.image, address)
            return node
        })
        return { guid, key: key(resource, guid), type: "Prefab", nodes }
    }

    const preview = document(prefab, "Sprite")
    const main = document(scene, "Instance")
    if (main.key === preview.key) fail("duplicate_key", main.key)
    const b = button.props
    const fx = burst.props
    properties(b, ["id", "x", "y", "width", "height", "enabled", "action"], "Button")
    properties(b.enabled, ["op", "field"], "Button.enabled")
    properties(fx, ["id", "on", "count", "lifetimeMs"], "Burst")
    if (b.id !== "claim" || b.enabled.op !== "read" || b.enabled.field !== "canClaim" ||
        b.action !== "claim" || fx.id !== "stars" || fx.on !== b.action) fail("binding", "reward")
    record("reward/" + b.id, button)
    record("reward/" + fx.id, burst)
    for (const el of [button, burst]) {
        for (const [name, [min, max]] of Object.entries(limits[el.kind])) {
            const value = el.props[name]
            if (!Number.isInteger(value) || value < min || value > max) {
                fail("range", source + ":" + sites.get("reward/" + el.props.id).line + " " + el.kind + "." + name)
            }
        }
    }
    return {
        "main.json": main,
        "preview.json": preview,
        "reward.json": { version: 1, button: b, effect: fx },
        "origins.json": { source, sha256: digest(bytes), sites: Object.fromEntries(sites) }
    }
}

// The production Baker still validates dependencies and identity history.
export function buildTrusted(entry, output) {
    const src = fs.readFileSync(entry)
    const temp = fs.mkdtempDisposableSync(path.join(os.tmpdir(), "nova-tsx-"))
    let stage
    try {
        const name = path.basename(entry)
        const bundle = lower(compileModule(temp.path, src, name), name, src)
        const parent = path.dirname(output)
        fs.mkdirSync(parent, { recursive: true })
        stage = fs.mkdtempDisposableSync(path.join(parent, ".nova-stage-"))
        const hashes = {}
        for (const [name, doc] of Object.entries(bundle)) {
            if (name === "origins.json") doc.outputs = { ...hashes }
            const data = JSON.stringify(doc, null, 2) + "\n"
            fs.writeFileSync(path.join(stage.path, name), data)
            hashes[name] = digest(data)
        }
        if (fs.existsSync(output)) fail("output_exists", output)
        if (!src.equals(fs.readFileSync(entry))) fail("source_changed", entry)
        fs.renameSync(stage.path, output)
        stage = undefined
        return hashes
    } finally {
        stage?.remove()
        temp.remove()
    }
}

function sourceSite(entry, output, identity) {
    const bytes = fs.readFileSync(entry)
    const map = JSON.parse(fs.readFileSync(path.join(output, "origins.json"), "utf8"))
    if (digest(bytes) !== map.sha256 || path.basename(entry) !== map.source) fail("source_changed", entry)
    for (const name of ["main.json", "preview.json", "reward.json"]) {
        if (digest(fs.readFileSync(path.join(output, name))) !== map.outputs[name]) fail("output_changed", name)
    }
    if (!Object.hasOwn(map.sites, identity)) fail("unknown_identity", identity)
    const at = map.sites[identity]
    const anchor = indexTags(bytes).get(at.line + ":" + at.column)
    if (anchor?.tag.tagName.getText() !== at.kind || anchor.site.start !== at.start ||
        anchor.site.end !== at.end) fail("invalid_site", identity)
    const shared = Object.values(map.sites).filter(site => site.start === at.start).length
    return { src: bytes.toString("utf8"), map, at, anchor, shared }
}

export function locate(entry, output, identity) {
    const { src, map, at, shared } = sourceSite(entry, output, identity)
    return { identity, source: map.source, base: map.sha256, kind: at.kind, line: at.line,
        column: at.column, identitiesAtSite: shared, snippet: src.slice(at.start, Math.min(at.end, at.start + 360)) }
}

// A syntactic proposal still needs an independent trusted rebuild.
export function proposeDropImage(entry, output, identity) {
    const { src, map, at, anchor, shared } = sourceSite(entry, output, identity)
    if (at.kind !== "Instance") fail("not_instance", identity)
    if (shared !== 1) fail("shared_site", identity)
    const main = JSON.parse(fs.readFileSync(path.join(output, "main.json"), "utf8"))
    const row = main.nodes.find(node => main.guid + "/" + node.localId === identity)
    const attrs = anchor.tag.attributes.properties
    if (!row?.image || attrs.some(p => !ts.isJsxAttribute(p))) fail("unsafe_edit", identity)
    const attr = key => attrs.find(p => p.name.getText() === key)
    const id = attr("localId")?.initializer
    const image = attr("image")
    if (!id || !ts.isStringLiteral(id) || id.text !== row.localId || !image) fail("unsafe_edit", identity)
    const start = /^\s*$/.test(src.slice(image.pos, image.getStart())) ? image.pos : image.getStart()
    return { status: "unverified", identity, base: map.sha256, before: row.image, line: at.line,
        candidate: src.slice(0, start) + src.slice(image.end) }
}

export function verifyDropImage(entry, output, identity, candidateDir) {
    const proposal = proposeDropImage(entry, output, identity)
    const read = (folder, name) => JSON.parse(fs.readFileSync(path.join(folder, name), "utf8"))
    const map = read(candidateDir, "origins.json")
    if (map.sha256 !== digest(proposal.candidate)) fail("candidate_changed", identity)
    for (const name of ["main.json", "preview.json", "reward.json"]) {
        const expected = read(output, name)
        if (name === "main.json") {
            const row = expected.nodes.find(n => expected.guid + "/" + n.localId === identity)
            delete row.image
        }
        const data = fs.readFileSync(path.join(candidateDir, name))
        if (digest(data) !== map.outputs[name] || !isDeepStrictEqual(JSON.parse(data), expected)) {
            fail("unexpected_diff", name)
        }
    }
    return { status: "verified_data_diff", identity, field: "image", base: proposal.base, candidate: map.sha256 }
}

if (process.argv[1] && pathToFileURL(process.argv[1]).href === import.meta.url) {
    const [, , mode, entry, output, identity, candidate] = process.argv
    const print = data => console.log(JSON.stringify(data))
    try {
        if (mode === "--describe") {
            print(describe(entry))
        } else if (mode === "--locate" && identity) {
            print(locate(entry, output, identity))
        } else if (mode === "--propose-drop-image" && identity) {
            print(proposeDropImage(entry, output, identity))
        } else if (mode === "--check-drop-image" && candidate) {
            print(verifyDropImage(entry, output, identity, candidate))
        } else if (mode === "--trusted" && entry && output) {
            const child = spawnSync(process.execPath, ["--max-old-space-size=256", tool, "--worker", entry, output],
                { timeout: 30000, stdio: "inherit" })
            if (child.error) throw child.error
            process.exitCode = child.status ?? 1
        } else if (mode === "--worker" && entry && output) {
            print({ files: buildTrusted(entry, output) })
        } else {
            console.error("Usage: node compile.mjs --describe [tag]")
            console.error("       node compile.mjs --trusted reviewed.tsx fresh-output-directory")
            console.error("       node compile.mjs --locate reviewed.tsx generated-directory identity")
            console.error("       node compile.mjs --propose-drop-image reviewed.tsx generated-directory guid/localId")
            console.error("       node compile.mjs --check-drop-image reviewed.tsx generated-directory guid/localId candidate-directory")
            process.exitCode = 2
        }
    } catch (err) {
        console.error(JSON.stringify({ error: err.code || "authoring", detail: err.message }))
        process.exitCode = 1
    }
}
