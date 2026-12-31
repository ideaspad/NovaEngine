"""Rebuild eight provisional LBAUDIT-01 inputs from the shipping matrices.

No application execution, device attestation, independent sign-off or retirement.
The desktop matrix lives beside packages/. Windows and Web roots contain kit/,
shipping-{native,managed}/ and the saved isolation reports. The Android matrix
is under reports/ beside apps/, kit/ and archives/ from build_matrix.py.
Inputs are read only. --out must be a new external directory.

Replay the original Web packages with the release bundle auditor. A failed
audit retains its findings and exits 1. Missing evidence exits 2.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import stat
import struct
import sys
import zipfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path[:0] = [str(HERE), str(HERE.parent / "platform"), str(HERE.parent / "platform" / "web"),
                str(HERE.parent / "platform" / "android"), str(ROOT / "tools/project_builder")]
import check_link_evidence as web_link
import check_matrix
import check_release_bundle_manifest as bundle
import check_shipping_isolation as isolation
from nova_builder import platform as builder
import verify_apk

LANGUAGES = ("native", "managed")
HOST = "lib/arm64-v8a/libnova_android_host.so"
require = builder._check


def pinned(path: Path, pin: str) -> dict:
    require(bundle._is_digest(pin), f"missing or invalid pin for {path}")
    return bundle._load_json_file(path, str(path), pin=pin)[0]


def verify_zip(folder: Path, key: str, archive: dict, row: dict) -> None:
    name = key.replace("/", "-") + ".zip"
    require(archive["file"] == name, f"unexpected archive for {key}")
    path = bundle._resolve_child_path(folder, name, "archive")
    require(path.stat().st_size == archive["size"] and builder._sha(path) == archive["sha256"],
            f"archive digest or size mismatch: {key}")
    expected = {"app/" + rel: pin for rel, pin in row["files"].items()}
    expected["receipt.json"] = row["receipt"]
    with zipfile.ZipFile(path) as z:
        require(sorted(z.namelist()) == sorted(expected), f"archive inventory mismatch: {key}")
        for entry in z.infolist():
            require(not stat.S_ISLNK(entry.external_attr >> 16), f"linked ZIP entry: {entry.filename}")
            with z.open(entry) as stream:
                actual = hashlib.file_digest(stream, "sha256").hexdigest()
            require(actual == expected[entry.filename], f"wrong archive member: {key}/{entry.filename}")


def verify_package(root: Path, folder: Path, matrix: dict, key: str) -> dict:
    row = matrix["builds"][key]
    receipt = pinned(folder / "receipt.json", row["receipt"])
    target, language = receipt["target"], receipt["language"]
    android = target == "android"
    prefix = f"android/{receipt['backend']}" if android else target
    require(key == f"{prefix}/shipping/{language}" and receipt["profile"] == "shipping",
            f"wrong variant: {key}")
    inputs = receipt["inputs"]
    for field in ("target", "language", "profile", "buildId", "files", "content"):
        require(row[field] == receipt[field], f"{key}: matrix {field} mismatch")
    require(row["kit"] == inputs["kit"] and row["tools"] == inputs["tools"]
            and inputs["project"] == matrix["project"], f"{key}: different build inputs")
    if android:
        require(row["backend"] == receipt["backend"] and row["archives"] == receipt["archives"],
                f"{key}: Android link mismatch")
    builder._deployment(folder / "app", receipt)
    blocks = {slot: check_matrix.assets(folder / "app" / slot) for slot in ("p", "q")}
    require(builder._canonical(blocks) == builder._canonical(row["assets"]),
            f"{key}: cooked asset blocks differ from matrix")
    builder._match(builder._files(folder / "src"), inputs["sources"], folder / "src")
    kit_dir = bundle._resolve_child_path(root, "kit", "kit")
    kit = pinned(kit_dir / "kit.json", inputs["kit"])
    require(kit["schema"] == "nova.platform.kit.v1" and kit["target"] == target
            and kit["languageBuildId"] == receipt["sdkBuildId"] and kit["sdkSha256"] == inputs["sdkSha256"],
            f"{key}: kit identity mismatch")
    builder._match(builder._files(kit_dir, exclude="kit.json"), kit["files"], kit_dir)
    for name, digest in receipt["archives"].items():
        rel = "sdk/" + name
        require(kit["files"][rel] == digest and
                builder._sha(bundle._resolve_child_path(kit_dir, rel, "library")) == digest,
                f"{key}: wrong library {name}")
    path = bundle._resolve_child_path(folder, "work/" + receipt["map"], "link map")
    require(builder._sha(path) == receipt["mapSha256"], f"{key}: wrong link map")
    return receipt


def android_symbols(data: bytes) -> tuple[list[str], list[str]]:
    """Read only AArch64 .dynsym. A .symtab definition alone is not an export."""
    require(data[:6] == b"\x7fELF\x02\x01" and struct.unpack_from("<H", data, 18)[0] == 183,
            "expected little-endian arm64 ELF")
    start, = struct.unpack_from("<Q", data, 40)
    size, count = struct.unpack_from("<HH", data, 58)
    require(size == 64 and start + size * count <= len(data), "invalid ELF section table")
    sections = list(struct.iter_unpack("<IIQQQQIIQQ", data[start:start + size * count]))
    tables = [s for s in sections if s[1] == 11]  # SHT_DYNSYM
    require(len(tables) == 1, "expected one dynamic symbol table")
    table = tables[0]
    require(table[9] == 24 and table[6] < count and table[4] + table[5] <= len(data), "bad .dynsym")
    strings = sections[table[6]]
    require(strings[1] == 3 and strings[4] + strings[5] <= len(data), "bad .dynstr")
    names = data[strings[4]:strings[4] + strings[5]]
    imports, exports = [], []
    for offset, info, other, index, _, _ in struct.iter_unpack("<IBBHQQ", data[table[4]:table[4] + table[5]]):
        if not offset or (info >> 4) not in (1, 2) or (other & 3) not in (0, 3):
            continue
        end = names.find(b"\0", offset)
        require(end > offset, "bad dynamic symbol name")
        (exports if index else imports).append(names[offset:end].decode())
    return imports, exports


def binary_surface(folder: Path, receipt: dict, row: dict, web: dict) -> tuple[dict, list[str]]:
    target = receipt["target"]
    entry = folder / "app" / receipt["entry"]
    if target == "windows":
        pe = isolation._parse_pe(entry.read_bytes(), entry.name)
        imports, exports, libraries = pe["importSymbols"], pe["exports"], pe["importDlls"]
    elif target == "android":
        apk = row["apk"]
        actual = verify_apk.inspect_apk_contents(entry, receipt)
        require(all(apk[k] == v for k, v in actual.items()) and apk["shippingIsolated"] is True,
                f"{folder.name}: Android package mismatch")
        require(type(apk["toolchain"]["signatureVerified"]) is bool, "invalid APK signature evidence")
        with zipfile.ZipFile(entry) as z:
            host = z.read(HOST)
        libraries = isolation._parse_elf(host, HOST)["needed"]
        require(libraries == apk["needed"] == apk["toolchain"]["needed"], "Android dependencies mismatch")
        imports, exports = android_symbols(host)
    else:
        modules = web["modules"].values()
        imports = [name for module in modules for name in module["imports"]]
        exports = [name for module in modules for name in module["exports"]]
        libraries = []
    return {"importedSymbols": sorted(set(imports)), "exportedSymbols": sorted(set(exports))}, libraries


def replay_isolation(path: Path, artifact: Path, target: str, runtime: tuple[Path, str] | None) -> tuple[dict, str]:
    saved, pin = bundle._load_json_file(path, "saved shipping isolation")
    if runtime:
        require(bundle._is_digest(runtime[1]), "invalid runtime manifest pin")
    actual = isolation.audit_target(artifact, target, runtime_provenance=runtime)
    # The source can be relocated. The path is diagnostic, never an input location.
    require(isinstance(saved["path"], str) and saved["path"], "missing isolation source path")
    require(builder._canonical({**saved, "path": actual["path"]}) == builder._canonical(actual),
            f"isolation replay mismatch: {path}")
    require(actual["status"] == "PASSED" and not actual["findings"], f"shipping isolation failed: {path}")
    return actual, pin


def leakage_markers(checked: dict) -> dict:
    # These flags cover the static markers from the original scanner. A device
    # run and confirmation of runtime reachability are separate, missing checks.
    counts = checked["summaryByCategory"]
    return {
        "novaInspectPresent": counts.get("dev_inspect", 0) > 0,
        "devControlReachable": counts.get("dev_inspect", 0) > 0,
        "traceLinked": counts.get("nova_trace", 0) > 0,
        "sourcesJsonPresent": counts.get("sources_json", 0) > 0,
        "privateHeadersPresent": counts.get("private_header", 0) > 0,
        "localPathsPresent": counts.get("local_path", 0) > 0,
        "shippingIsolationReport": checked,
    }


def delivery(folder: Path, receipt: dict, name: str) -> dict:
    pin = receipt["content"][name]["delivery"]
    slot = pinned(folder / "app" / name / "delivery.json", pin)
    require("deliverySha256" not in slot and "files" not in slot, "ambiguous delivery metadata")
    return {**slot, "deliverySha256": pin,
            "files": sorted(path for path in receipt["files"] if path.startswith(name + "/"))}


def prepare_one(root: Path, matrix: dict, matrix_pin: str, key: str, runtime_pin: str | None,
                web_proof: dict, web_pin: str) -> dict:
    target, *backend, _, language = key.split("/")
    android = target == "android"
    managed = language == "managed"
    row = matrix["builds"][key]
    runtime = None
    if android:
        name = f"apk-{backend[0]}-shipping-{language}"
        folder = bundle._resolve_child_path(root, "apps/" + name, "Android application")
        saved = root / "reports" / f"isolation-{name}.json"
        if managed:
            runtime = (root / "reports" / f"runtime-{name}.json", runtime_pin)
    else:
        folder = bundle._resolve_child_path(root, "shipping-" + language, "desktop application")
        saved = root / f"{language}-raw.json"
        if target == "windows" and managed:
            saved = root / "managed-prov2.json"
            runtime = (root / "prov2.json", runtime_pin)
    receipt = verify_package(root, folder, matrix, key)
    artifact = folder / "app"
    if android:
        artifact /= receipt["entry"]
    web = web_proof[language] if target == "web" else {}
    symbols, libs = binary_surface(folder, receipt, row, web)
    checked, saved_pin = replay_isolation(saved, artifact, target, runtime)
    inputs = {
        "matrixSha256": matrix_pin, "archive": matrix["archives"][key], "matrixKey": key,
        "kitSha256": row["kit"], "sdkSha256": receipt["inputs"]["sdkSha256"],
        "libraryDigests": receipt["archives"], "mapSha256": receipt["mapSha256"],
        "savedIsolationSha256": saved_pin, "artifactScope": "apk" if android else "app-directory",
        "executionScope": "offline-static-only", "signatureScope": "matrix-apk-toolchain" if android else "none",
        "unverified": [
            "physicalExecution", "runtimeControlReachability", "independentReview", "distributionSigning",
        ],
    }
    if web:
        # Map evidence is separate. Never label internal definitions as deployed WASM exports.
        inputs.update(webLinkSha256=web_pin, webLinkEvidence=web)
    if runtime:
        inputs["runtimeManifestSha256"] = runtime[1]
    if android:
        inputs["apkToolchain"] = row["apk"]["toolchain"]
        inputs["unverified"].append("androidDebuggable")
    size = artifact.stat().st_size if android else sum(
        (artifact / name).stat().st_size for name in receipt["files"]
    )
    return {
        "schema": bundle.SCHEMA_TARGET_REPORT, "target": target, "profile": receipt["profile"],
        "abi": receipt["inputs"]["abi"], "language": language, "buildId": receipt["buildId"],
        "sdkBuildId": receipt["sdkBuildId"], "sourceEvidence": inputs,
        "linkIsolation": {"backend": receipt["backend"], "archives": sorted(receipt["archives"]),
                          "dynamicLibs": libs},
        "symbolIsolation": symbols,
        "assetDelivery": {"slots": {k: delivery(folder, receipt, k) for k in ("p", "q")}},
        "entrypoints": {"entry": receipt["entry"], "artifactBytes": size, "artifactSha256": checked["sha256"]},
        "leakageCheck": leakage_markers(checked),
        "evidence": {"deviceExecution": "not_run", "receiptSha256": row["receipt"],
                     "signed": android and row["apk"]["toolchain"]["signatureVerified"] is True},
    }


def write_new(path: Path, document: dict) -> str:
    data = builder._canonical(document) + b"\n"
    with path.open("xb") as stream:
        stream.write(data)
    return hashlib.sha256(data).hexdigest()


def prepare(args: argparse.Namespace) -> dict:
    desktop_path, desktop_pin = args.desktop
    android_path, android_pin = args.android
    android_root = Path(android_path).parent.parent
    roots = {"windows": args.windows_root, "web": args.web_root, "android": android_root}
    packages = Path(desktop_path).parent / "packages"
    out = args.out.resolve()
    require(not out.exists() and not any(out.is_relative_to(x.resolve())
            for x in (ROOT, *roots.values(), Path(desktop_path).parent)), "expected a new external output directory")
    for directory in (*roots.values(), Path(android_path).parent, Path(desktop_path).parent):
        builder._plain(directory)
    desktop = pinned(Path(desktop_path), desktop_pin)
    android = pinned(Path(android_path), android_pin)
    require(desktop["schema"] == "nova.platform.matrix.v1" and
            android["schema"] == "nova.platform.android.matrix.v1" and desktop["project"] == android["project"],
            "matrix schema or project mismatch")
    sources = [(args.web_root / f"shipping-{lang}", desktop["builds"][f"web/shipping/{lang}"]["receipt"])
               for lang in LANGUAGES]
    proof = web_link.capture(*sources)
    web_link.replay(proof, Path(args.web_link[0]), args.web_link[1])
    reports = {}
    for target, root in roots.items():
        matrix, pin, zips = ((android, android_pin, root / "archives") if target == "android"
                              else (desktop, desktop_pin, packages))
        bundle._check_plain_path(zips, "package directory")
        for backend in bundle.PLATFORM_SPEC[target]["backends"]:
            prefix = f"android/{backend}" if target == "android" else target
            runtime = {"d3d12": args.windows_runtime_pin, "gles3": args.gles3_runtime_pin,
                       "vulkan": args.vulkan_runtime_pin}.get(backend)
            for lang in LANGUAGES:
                key = f"{prefix}/shipping/{lang}"
                verify_zip(zips, key, matrix["archives"][key], matrix["builds"][key])
                reports[key] = prepare_one(root, matrix, pin, key, runtime, proof, args.web_link[1])
    args.out.mkdir(parents=True)
    targets = {}
    for key, report in reports.items():
        name = key.replace("/", "-") + ".json"
        digest = write_new(out / name, report)
        targets.setdefault(report["target"], {"variants": []})["variants"].append({"path": name, "sha256": digest})
    path = out / "manifest.json"
    pin = write_new(path, {"schema": bundle.SCHEMA_MANIFEST, "targets": targets})
    result = bundle.load_and_aggregate_manifest(
        path, pin=pin, web_packages=(args.web_root, Path(desktop_path), desktop_pin,
                                     Path(args.web_link[0]), args.web_link[1]))
    write_new(out / "audit.json", result)
    return result


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for item in ("desktop", "android", "web-link"):
        parser.add_argument("--" + item, nargs=2, required=True, metavar=("FILE", "SHA256"))
    for item in ("windows-root", "web-root", "out"):
        parser.add_argument("--" + item, type=Path, required=True)
    for item in ("windows", "gles3", "vulkan"):
        parser.add_argument("--" + item + "-runtime-pin", required=True)
    try:
        result = prepare(parser.parse_args(argv))
    except (OSError, ValueError, KeyError, TypeError, struct.error, zipfile.BadZipFile, RuntimeError) as exc:
        print(f"shipping preflight failed: {exc}", file=sys.stderr)
        return 1
    print(json.dumps({k: result[k] for k in ("manifestSha256", "verdict", "missingVariants",
                                             "findingCount", "blockerCount", "findings")}, sort_keys=True))
    return 1 if result["verdict"] == "FAILED" else 2


if __name__ == "__main__":
    raise SystemExit(main())
