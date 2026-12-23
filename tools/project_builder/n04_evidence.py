"""Read-only N04 comparison for release-2d Nano AOT packages.

Supply an independently pinned Ed25519 public key and frozen directories with
their path -> SHA-256 inventories. Exit 1 rejects evidence, 2 means incomplete.
Only --packages-only allows exit 0 for matching supplied packages. Neither an
engine inventory nor a template proves which executable was deployed.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import stat
import sys

# Resolve the CLI helpers from the same checkout even in Python safe-path mode.
if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parent))

from nova_builder.baker_bridge import _NPAC_HEADER, _NPAC_RECORD
from nova_builder.enhanced_profile import EnhancedProfileError, resolve_presentation_profile
from nova_builder.manifest import canonical_json_bytes, validate_manifest
from nova_builder.pipeline import (
    PipelineError, _compute_template_fingerprint, _project_build_id, _resolve_api_schema_and_gate,
    _resolve_web_simulation_mode,
)


TARGETS = {
    "WebGL2": ("web", "release-2d-web-static", "wasm32"),
    "GLES3": ("android", "release-2d-mobile", "arm64-v8a"),
    "Vulkan": ("android", "release-2d-mobile", "arm64-v8a"),
    "D3D12": ("windows", "release-2d-windows-static", "x64"),
    "Metal": ("ios", "release-2d-mobile", "arm64"),
}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def distinct(pairs):
    obj = dict(pairs)
    require(len(obj) == len(pairs), "duplicate JSON field")
    return obj


def read(path):
    return json.loads(path.read_bytes(), object_pairs_hook=distinct)


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def fingerprint(obj):
    raw = json.dumps(obj, sort_keys=True, separators=(",", ":"), allow_nan=False)
    return hashlib.sha256(raw.encode()).hexdigest()


def files(root):
    result = {}

    def visit(path):
        info = path.lstat()
        require(not stat.S_ISLNK(info.st_mode)
                and not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT,
                f"linked input: {path}")
        if stat.S_ISDIR(info.st_mode):
            for child in path.iterdir():
                visit(child)
        else:
            require(stat.S_ISREG(info.st_mode), f"non-regular input: {path}")
            result[path.relative_to(root).as_posix()] = digest(path)

    visit(root)
    require(result and root.is_dir(), f"empty or missing input: {root}")
    return result


def freeze(root, inventory):
    actual = files(root)
    expected = read(inventory)
    require(actual == expected, f"inventory mismatch: {root}")
    return actual


def verify_signature(root, key, **versions):
    public = key.read_text(encoding="utf-8-sig").strip().lower()
    require(re.fullmatch("[0-9a-f]{64}", public), "invalid public key")
    result = validate_manifest(root / "build-manifest.json", strict_licenses=True,
                               trusted_public_keys_hex={public}, **versions)
    require(result["ok"] and result["signatureVerified"] and result["signingKeyTrusted"],
            f"manifest signature or validation failed: {root}: {result['errors']}")
    return hashlib.sha256(bytes.fromhex(public)).hexdigest()


def identity(label, manifest, bootstrap, project, source, api):
    target, profile, abi = TARGETS[label]
    caps = manifest["capabilityTable"]
    require((manifest["target"], manifest["profile"], caps["target"], caps["profile"],
             caps["gpuBackend"], caps["abis"]) == (target, profile, target, profile, label, [abi]),
            f"target mismatch: {label}")
    for field in ("gameId", "projectName", "runtimeMode"):
        require(manifest[field] == bootstrap[field] == project[field], f"project mismatch: {field}")
    require(bootstrap["profile"] == profile and bootstrap["buildId"] == manifest["buildId"]
            and bootstrap["bundleId"] == "bootstrap", "bootstrap mismatch")
    entry = project["entryScript"]
    expected = {name: source[name] for name in project["requiredProjectFiles"]}
    require(bootstrap["sources"] == expected, "source map mismatch")
    program = {"programId": project["gameId"] + ":" + entry,
               "programHash": expected[entry], "apiSchemaSha256": api}
    require(manifest["staticProgramManifest"] == bootstrap["staticProgramManifest"] == program
            and manifest["apiSchemaSha256"] == bootstrap["apiSchemaSha256"] == api, "program mismatch")
    runtime = bootstrap["runtime2d"]
    require(runtime["entryScript"] == runtime["aotScriptSource"]["path"] == entry
            and runtime["aotScriptSource"]["sha256"] == expected[entry]
            and runtime["scriptBackend"] == manifest["scriptBackend"] == "dascript_nano_aot",
            "AOT mismatch")
    for name in ("width", "height", "initialLevelId", "initialSceneName", "initialLocale", "atlasManifestJson"):
        require(runtime[name] == project["runtime2d"][name], f"runtime mismatch: {name}")
    return {name: value for name, value in expected.items() if name != entry}


def verify_build_id(manifest, project, source, templates):
    """A valid old package may reference every source file but a different project catalog."""
    target = manifest["target"]
    template_digest = _compute_template_fingerprint(templates, target)
    require(template_digest, f"missing templates for {target}")
    shader_sources = {}
    for item in project.get("shaderPasses") or []:
        for role in ("vertex", "fragment"):
            stage = item.get(role)
            if isinstance(stage, list) and len(stage) == 3 and stage[1] in source:
                shader_sources[stage[1]] = source[stage[1]]
    identity_fields = ("toolchainLockSha256", "toolchainTarget")
    expected = _project_build_id(
        project_cfg=project, project_name=project["projectName"], game_id=project["gameId"],
        target=target, profile=manifest["profile"], policy=manifest["capabilityTable"],
        toolchain_identity={key: manifest[key] for key in identity_fields if key in manifest},
        compile_native=manifest["delivery"]["compiled"], native_inputs="nativePackageSha256" in manifest,
        template_digest=template_digest, shader_source_fingerprints=shader_sources,
        runtime_mode=project["runtimeMode"],
        web_script_profile=manifest["delivery"].get("webScriptProfile", "interpreter"),
        schema_hash=hashlib.sha256(canonical_json_bytes(project.get("schema", {"assetSchema": 1}))).hexdigest(),
        api_schema_sha256=manifest["apiSchemaSha256"], feature_hash=manifest["featureHash"],
        source_fingerprints={key: source[key] for key in project["requiredProjectFiles"]},
        async_levels=project.get("runtime2d", {}).get("asyncLevelLoading", False),
        web_simulation_mode=_resolve_web_simulation_mode(project),
    )
    require(manifest["buildId"] == expected, "project, template or build inputs mismatch")


def common_presentation(root, manifest, bootstrap, project, expected, artifacts, engine):
    """Validate signed platform fields before comparing the target-independent values."""
    profile = bootstrap.get("presentationProfile")
    catalog = bootstrap.get("presentationCatalog")
    common = {}
    for field in ("presentationProfile", "presentationCatalog"):
        require(manifest.get(field) == bootstrap.get(field), f"mismatched {field}")
    if profile is not None or project.get("presentationProfile") is not None:
        try:
            resolved = resolve_presentation_profile(
                project, target=manifest["target"], profile_name=manifest["profile"],
                gpu_backend=manifest["capabilityTable"]["gpuBackend"], enabled_modules=manifest["enabledModules"],
                third_party_licenses=manifest["thirdPartyLicenses"], engine_root=engine)
        except EnhancedProfileError as error:
            raise ValueError(f"invalid presentation profile: {error}") from error
        require(isinstance(profile, dict) and fingerprint(profile) == fingerprint(resolved),
                "presentation profile mismatch")
        platform = {"target", "profile", "gpuBackend", "summarySha256"}
        common["presentationProfile"] = {k: v for k, v in profile.items() if k not in platform}

    source = project.get("presentationCatalog")
    if catalog is None:
        require(not source or source.get("enabled") is False, "missing presentation catalog")
        return common, set()
    require(isinstance(source, dict) and source.get("enabled", True) is True, "unexpected catalog")
    backend = manifest["capabilityTable"]["gpuBackend"]
    require(catalog["profile"] == manifest["target"] + "_" + backend.lower(), "catalog profile mismatch")
    for field in ("manifest", "catalog", "payload"):
        require(artifacts[catalog[field + "Path"]] == catalog[field + "Sha256"], "catalog artifact mismatch")
    info = read(root / catalog["manifestPath"])
    require(info["profile"] == catalog["profile"] and info["buildId"] == catalog["buildId"],
            "catalog identity mismatch")
    # The signed sidecar repeats the backend profile. Compare all other contents of that file.
    common["presentationCatalog"] = {k: v for k, v in catalog.items() if k != "profile"}
    common["presentationCatalog"]["manifestSha256"] = fingerprint({k: v for k, v in info.items() if k != "profile"})
    only = spine_sources(root, catalog, info, source, expected, manifest["cookedBundle"]["assets"], artifacts)
    return common, only


def spine_sources(root, catalog, info, source, expected, cooked, artifacts):
    """Only a verified Spine binary may be present as cooked data without a loose delivery asset."""
    assets = source.get("assets", [])
    require(len({x["path"] for x in assets}) == len(assets), "duplicate presentation path")
    require(all(x["path"] in expected for x in assets), "unknown presentation path")
    guids = [x["guid"].lower() for x in assets if x.get("guid")]
    require(len(set(guids)) == len(guids), "duplicate presentation GUID")
    declared = {x["guid"].lower(): x for x in assets if x["kind"] == "Spine"}
    rows = info["records"]
    require(len(declared) == sum(x["kind"] == 8 for x in rows), "Spine count mismatch")
    if not declared:
        return set()
    require(catalog["spineEnabled"] is True and source.get("allowSpine", True) is True, "Spine disabled")
    binary = (root / catalog["catalogPath"]).read_bytes()
    payload = (root / catalog["payloadPath"]).read_bytes()
    # verify_signature already ran the baker bridge's NPAC structural and digest checks.
    count = _NPAC_HEADER.unpack_from(binary)[4]
    require(count == len(rows), "NPAC record count mismatch")
    records = [_NPAC_RECORD.unpack_from(binary, _NPAC_HEADER.size + i * _NPAC_RECORD.size) for i in range(count)]
    edges = _NPAC_HEADER.size + count * _NPAC_RECORD.size
    only = set()
    for row, record in zip(rows, records, strict=True):
        guid, variant, kind, body, version, start, size, first, n, _, checksum = record
        key = f"{guid:016x}"
        require((key, variant, kind, body, version, start, size, checksum.hex()) ==
                (row["guid"], row["variant"], row["kind"], row["bodyVersion"], row["contentVersion"],
                 row["payloadOffset"], row["payloadBytes"], row["sha256"]), "NPAC record mismatch")
        if kind != 8:
            continue
        require(key in declared, "Spine GUID mismatch")
        asset = declared[key]
        path = asset["path"]
        require(path.lower().endswith(".spn1") and path not in only, "invalid Spine source")
        refs = []
        for i in range(first, first + n):
            index = int.from_bytes(binary[edges + i * 4:edges + i * 4 + 4], "little")
            child = records[index]
            refs.append({"guid": f"{child[0]:016x}", "variant": child[1]})
        require(refs == row["dependencies"] and sorted(x["guid"] for x in refs)
                == sorted(value.lower() for value in asset.get("dependencies", [])), "Spine dependency mismatch")
        raw = [x for x in cooked if x["sourcePath"] == path]
        require(len(raw) == 1 and raw[0]["type"] == "Blob" and raw[0]["format"] == "RAW"
                and raw[0]["sha256"] == artifacts[raw[0]["cookedPath"]] == expected[path], "Spine cooked mismatch")
        blob = (root / raw[0]["cookedPath"]).read_bytes()
        span = payload[start:start + size]
        require(blob.startswith(b"SPN1") and raw[0]["size"] == len(blob)
                and hashlib.sha256(blob).hexdigest() == expected[path]
                and span == b"NBL1" + blob and hashlib.sha256(span).digest() == checksum,
                "Spine payload mismatch")
        only.add(path)
    return only


def check_assets(manifest, bootstrap, project, expected, artifacts, catalog_only=()):
    names = {"zh-Hans": "localeZhHans", "zh-Hant": "localeZhHant", "en-US": "localeEnUs"}
    locales = {names.get(code, "locale:" + code): path for code, path in project["locales"].items()}
    assets = bootstrap["deliveryAssets"]
    require(locales.keys() <= assets.keys(), "missing locale")
    covered = set()
    for role, asset in assets.items():
        source = locales.get(role) or (role.split(":", 1)[1] if ":" in role else project[role])
        require(source in expected and expected[source] == asset["sha256"] == artifacts[asset["path"]],
                f"delivery mismatch: {role}")
        covered.add(source)
    require(covered.isdisjoint(catalog_only) and covered.union(catalog_only) == expected.keys(), "missing asset")
    cooked = manifest["cookedBundle"]
    profile = manifest["target"] + "_" + manifest["capabilityTable"]["gpuBackend"].lower()
    require(cooked["profile"] == profile and all(cooked[k] == v for k, v in bootstrap["cookedBundle"].items()),
            "cooked descriptor mismatch")
    normalized = {}
    for row in cooked["assets"]:
        require(artifacts[row["cookedPath"]] == row["sha256"], "cooked file mismatch")
        normalized[row["sourcePath"]] = {k: v for k, v in row.items() if k != "cookedPath"}
    require(normalized.keys() == expected.keys()
            and len(normalized) == len(cooked["assets"]) == cooked["assetCount"], "cooked coverage")
    return normalized


def subpackages(root, manifest, project, artifacts):
    rows = project["subpackages"]
    parts = manifest["subpackages"]
    names = {row["name"] for row in rows}
    require(len(names) == len(rows) and parts.keys() == names | {"bootstrap"}, "subpackage coverage")
    require(parts["bootstrap"]["root"] == "content/bootstrap.pak", "bootstrap path mismatch")
    result = {}
    for row in rows:
        name = row["name"]
        spec = parts[name]
        require(artifacts[spec["root"]] == spec["sha256"], f"subpackage hash: {name}")
        payload = read(root / spec["root"])
        require(payload["buildId"] == manifest["buildId"] and payload["bundleId"] == name
                and sorted(payload["assets"]) == sorted(row["assets"])
                and sorted(spec["dependencies"]) == sorted(row["dependencies"]), f"subpackage mismatch: {name}")
        result[name] = {"assets": payload["assets"], "dependencies": spec["dependencies"]}
    return result


def generated(root, label, manifest, artifacts):
    actual = files(root)
    require(actual.pop("native_package.json") == manifest["nativePackageSha256"], "native descriptor digest")
    doc = read(root / "native_package.json")
    require(doc["files"] == actual and actual, "generated files mismatch")
    require((doc["target"], doc["backend"], doc["buildId"]) == (manifest["target"], label, manifest["buildId"])
            and doc["program"] == manifest["staticProgramManifest"]["programHash"]
            and doc["prewarm"] == manifest["prewarmManifest"]["sha256"]
            and [doc["nvsh"]] == [v for k, v in artifacts.items() if k.endswith(".nvsh")],
            "native descriptor mismatch")


def audit(label, root, key, stage, project, source, api, engine, templates=None, **versions):
    actual = files(root)
    manifest = read(root / "build-manifest.json")
    artifacts = {row["path"]: row["sha256"] for row in manifest["artifacts"]}
    require(len(artifacts) == len(manifest["artifacts"])
            and artifacts == {k: v for k, v in actual.items() if k != "build-manifest.json"},
            "undeclared, missing or changed artifact")
    require(not any(k.lower().endswith(".das") for k in artifacts), "raw script")
    require(manifest["signing"]["signed"] is True and manifest["signing"]["algorithm"] == "Ed25519",
            "Ed25519 signature required")
    key_hash = verify_signature(root, key, **versions)
    bootstrap = read(root / "content/bootstrap.pak")
    expected = identity(label, manifest, bootstrap, project, source, api)
    common, only = common_presentation(root, manifest, bootstrap, project, expected, artifacts, engine)
    cooked = check_assets(manifest, bootstrap, project, expected, artifacts, only)
    verify_build_id(manifest, project, source, templates or engine / "templates")
    parts = subpackages(root, manifest, project, artifacts)
    shader = manifest["prewarmManifest"]
    require(shader == bootstrap["prewarmManifest"] and shader["backendType"] == label
            and artifacts[shader["path"]] == shader["sha256"]
            and read(root / shader["path"])["buildId"] == manifest["buildId"], "shader mismatch")
    if label != "WebGL2":
        generated(stage, label, manifest, artifacts)
    # Keep the historical content digest independent of target-specific IDs and paths.
    omit = {"buildId", "profile", "prewarmManifest", "cookedBundle"}
    content = {k: v for k, v in bootstrap.items() if k not in omit}
    content.update(common)
    content.update(subpackages=parts, normalizedCookedAssets=cooked)
    require(files(root) == actual, f"package changed during review: {label}")
    return {
        "buildId": manifest["buildId"], "engineABI": manifest["engineABI"], "schemaHash": manifest["schemaHash"],
        "manifestSha256": actual["build-manifest.json"], "fileTableSha256": fingerprint(actual),
        "contentSha256": fingerprint(content), "nativePackageSha256": manifest.get("nativePackageSha256"),
        "signatureVerified": True, "trustedKeySha256": key_hash, "delivery": manifest["delivery"],
        "toolchainLockSha256": manifest.get("toolchainLockSha256"),
    }


def summarize(targets):
    require(len(targets) >= 2, "need multiple targets")
    require(len({x["buildId"] for x in targets.values()}) == len(targets), "duplicate build ID")
    for field in ("contentSha256", "engineABI", "schemaHash"):
        require(len({x[field] for x in targets.values()}) == 1, f"cross-target mismatch: {field}")
    missing = sorted(TARGETS.keys() - targets.keys())
    gaps = ["missing package: " + label for label in missing]
    for label, row in targets.items():
        if not row["toolchainLockSha256"]:
            gaps.append(f"{label}: missing toolchain lock")
        if row["delivery"]["compiled"] is not True:
            gaps.append(f"{label}: template only, no final binary verified")
        gaps.append(f"{label}: engine provenance, toolchain and device execution not independently verified")
    return {"scope": "signed package inputs only", "packageInputsMatch": True, "notSupplied": missing,
            "targets": targets, "gaps": gaps, "n04Accepted": False, "releaseAccepted": False}


def compare(args):
    templates = (getattr(args, "templates", None) or args.engine / "templates").resolve()
    engine = freeze(args.engine, args.engine_inventory)
    source = freeze(args.source, args.inventory)
    project = read(args.source / "nova.project.json")
    paths = {k: args.source / k for k in project["requiredProjectFiles"] if k in source}
    api, _ = _resolve_api_schema_and_gate(project, args.source, paths)
    roots = {label: getattr(args, label) for label in TARGETS if getattr(args, label)}
    stages = dict(value.split("=", 1) for value in args.generated)
    require(len(stages) == len(args.generated) and stages.keys() <= roots.keys() - {"WebGL2"},
            "invalid generated overrides")
    targets = {}
    for label, root in roots.items():
        versions = {}
        key = args.key
        if label == "Metal":
            versions.update(expected_min_ios=args.min_ios, expected_msl=args.msl)
            key = args.metal_key or key
        elif label == "WebGL2":
            key = args.web_key or key
        stage = Path(stages.get(label, root.with_name(root.name + "-gen")))
        targets[label] = audit(label, root, key, stage, project, source, api, args.engine, templates, **versions)
    require(engine == freeze(args.engine, args.engine_inventory)
            and source == freeze(args.source, args.inventory), "inputs changed during review")
    return {**summarize(targets), "gameId": project["gameId"], "engineTreeSha256": fingerprint(engine),
            "sourceTreeSha256": fingerprint(source), "engineInventorySha256": digest(args.engine_inventory),
            "sourceInventorySha256": digest(args.inventory), "validatorSha256": digest(Path(__file__))}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("engine", "engine-inventory", "source", "inventory", "key"):
        parser.add_argument("--" + name, type=Path, required=True)
    for label in TARGETS:
        parser.add_argument("--" + ("web" if label == "WebGL2" else label.lower()), dest=label, type=Path)
    parser.add_argument("--generated", action="append", default=[], metavar="BACKEND=DIRECTORY")
    parser.add_argument("--templates", type=Path, help="Template root used by export (default: ENGINE/templates)")
    parser.add_argument("--web-key", type=Path)
    parser.add_argument("--metal-key", type=Path)
    parser.add_argument("--min-ios", type=lambda value: int(value, 0))
    parser.add_argument("--msl", type=lambda value: int(value, 0))
    parser.add_argument("--packages-only", action="store_true")
    parser.add_argument("--out", type=Path, help="Write a new JSON file instead of stdout")
    args = parser.parse_args(argv)
    try:
        report = compare(args)
        text = json.dumps(report, sort_keys=True, indent=2, allow_nan=False)
        if args.out:
            with args.out.open("x", encoding="utf-8") as stream:
                stream.write(text + "\n")
        else:
            print(text)
        return 0 if args.packages_only else 2
    except (OSError, ValueError, KeyError, TypeError, AttributeError, IndexError, PipelineError) as exc:
        print(f"N04 evidence rejected: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
