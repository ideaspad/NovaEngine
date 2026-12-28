"""LBSHIP-04 offline identity checks for .NET 10 Android arm64 package inputs.

No restore, signature verification, native loading or package execution. MATCHED
only compares the declared archive members, build outputs and APK contents.
"""
from __future__ import annotations

import argparse
import hashlib
import io
import json
from pathlib import Path, PurePosixPath
import re
import stat
import struct
import sys
import xml.etree.ElementTree as ET
import zipfile
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import check_assembly_store as store
import verify_apk

isolation = store.isolation
HOST = "Microsoft.Android.Runtime.CoreCLR.36.android-arm64"
CLR = "Microsoft.NETCore.App.Runtime.android-arm64"
MANAGED = "Microsoft.Android.Runtime.36.android"
DLL = "Mono.Android.Runtime.dll"
NATIVE = "runtimes/android-arm64/native/"
LIB = "lib/arm64-v8a/"
MEMBERS = {
    HOST: (NATIVE + "libnet-android.release.so", "Microsoft.Android.Runtimes"),
    CLR: (NATIVE + "libcoreclr.so", "Microsoft.NETCore.App"),
    MANAGED: ("runtimes/android/lib/net10.0/" + DLL, "Microsoft.Android"),
}
HEX = re.compile(r"[a-f0-9]{64}")
MIB = 1 << 20
ISOLATION_MANIFEST_SCHEMA = "nova.library.runtime_provenance.v1"
ISOLATION_RUNTIME_NAME = "Microsoft.Android.Runtime.CoreCLR.36"
ISOLATION_VENDOR = "Microsoft Corporation"
MONODROID_ALLOWED_PREFIX = "/Users/runner/work/1/s/android/src/native/"
STORE_ALLOWED_PREFIX = "/Users/runner/work/1/s/android/src/Mono.A"
MANAGED_ALLOWED_PREFIX = "/Users/runner/work/1/s/android/src/Mono.Android.Runtime/"


def _require(ok, message):
    if not ok:
        raise ValueError(message)


def _sha(raw):
    return hashlib.sha256(raw).hexdigest()


def _file(root, relative, limit):
    """Only fixed paths below the operator's roots. Never use a path from project.assets.json."""
    isolation._reject_symlink(root)
    path = root
    for part in PurePosixPath(relative).parts:
        path = path / part
        isolation._reject_symlink(path)
    _require(path.is_file() and 0 < path.stat().st_size <= limit, f"invalid input size or type: {path}")
    return path


def _source_lock(path, pin):
    raw = _file(path.parent, path.name, MIB).read_bytes()
    _require(_sha(raw) == pin, "source inventory digest mismatch")
    doc = isolation._load_json_strict(raw, str(path))
    _require(set(doc) == {"schema", "dotnetSdk", "manifestBand", "manifestSha256", "androidVersion",
                          "runtimeVersion", "androidCommit", "dotnetCommit", "readyToRunSha256", "packages"}
             and doc["schema"] == "nova.platform.android.runtime_sources.v1", "invalid source inventory")
    for key, pattern in (("androidVersion", r"36\.1\.[0-9]{1,6}"), ("runtimeVersion", r"10\.0\.[0-9]{1,6}"),
                         ("dotnetSdk", r"10\.0\.[0-9]{3}"), ("manifestBand", r"10\.0\.[0-9]00"),
                         ("androidCommit", r"[0-9a-f]{40}"), ("dotnetCommit", r"[0-9a-f]{40}")):
        _require(re.fullmatch(pattern, doc[key]), f"invalid {key}")
    pins = doc["packages"]
    _require(set(pins) == set(MEMBERS) and all(HEX.fullmatch(x) for x in
             [*pins.values(), doc["manifestSha256"], doc["readyToRunSha256"]]), "invalid source digests")
    return doc


def _workload(root, lock):
    version = lock["androidVersion"]
    relative = f"sdk-manifests/{lock['manifestBand']}/microsoft.net.sdk.android/{version}/WorkloadManifest.json"
    raw = _file(root, relative, MIB).read_bytes()
    _require(_sha(raw) == lock["manifestSha256"], "workload digest mismatch")
    doc = isolation._load_json_strict(raw, relative)
    _require(doc["version"] == version, "wrong Android workload version")
    for name in (HOST, MANAGED, "Microsoft.Android.Sdk.net10", "Microsoft.Android.Ref.36"):
        _require(doc["workloads"]["android"]["packs"].count(name) == 1 and
                 doc["packs"][name]["version"] == version, f"workload pack mismatch: {name}")


def _member(archive, name, limit):
    # Match one canonical location, rejecting a second basename in any path or case.
    leaf = PurePosixPath(name).name.casefold()
    matches = [e for e in archive.infolist() if PurePosixPath(e.filename).name.casefold() == leaf]
    _require(len(matches) == 1 and matches[0].filename == name, f"missing or ambiguous member: {name}")
    item = matches[0]
    _require(0 < item.file_size <= limit and not stat.S_ISLNK(item.external_attr >> 16),
             f"invalid member: {name}")
    return archive.read(item)


def _pack(root, name, lock):
    """The full signed archive is hashed as opaque bytes. Inflate only three bounded data entries."""
    core = name == CLR
    version = lock["runtimeVersion" if core else "androidVersion"]
    repo = "https://github.com/dotnet/" + ("dotnet" if core else "android")
    commit = lock["dotnetCommit" if core else "androidCommit"]
    member, framework = MEMBERS[name]
    folder = f"{name.lower()}/{version}/" if core else f"packs/{name}/{version}/"
    filename = f"{name.lower()}.{version}.nupkg" if core else name + ".nupkg"
    path = _file(root, folder + filename, 256 * MIB)
    with path.open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
        _require(digest == lock["packages"][name], f"NuGet digest mismatch: {name}")
        # CoreCLR contains a large unrelated static archive. Do not extract it.
        with zipfile.ZipFile(stream) as archive:
            entries = archive.infolist()
            _require(len(entries) <= 4096 and len({e.filename.casefold() for e in entries}) == len(entries)
                     and all("\\" not in e.filename and ".." not in PurePosixPath(e.filename).parts
                             and not e.filename.startswith("/") for e in entries), "ambiguous NuGet archive")
            _require(sum(e.filename.casefold().endswith(".nuspec") for e in entries) == 1,
                     "ambiguous NuGet specification")
            spec = _member(archive, name + ".nuspec", MIB)
            runtime_list = _member(archive, "data/RuntimeList.xml", MIB)
            data = _member(archive, member, 32 * MIB)

    metadata = ET.fromstring(spec).find("{*}metadata")
    _require(metadata is not None and [e.text for e in metadata.findall("{*}id")] == [name] and
             [e.text for e in metadata.findall("{*}version")] == [version], f"wrong NuGet identity: {name}")
    repos = metadata.findall("{*}repository")
    _require(len(repos) == 1 and repos[0].get("url") == repo and repos[0].get("commit") == commit,
             f"wrong repository or commit: {name}")
    listed = ET.fromstring(runtime_list)
    records = [e for e in listed if PurePosixPath(e.get("Path", "")).name.casefold()
               == PurePosixPath(member).name.casefold()]
    kind = "Managed" if name == MANAGED else "Native"
    _require(listed.get("FrameworkName") == framework and len(records) == 1
             and records[0].get("Path") == member and records[0].get("Type") == kind, "wrong RuntimeList")
    if name == MANAGED:
        _require(records[0].get("AssemblyName") == "Mono.Android.Runtime"
                 and records[0].get("PublicKeyToken") == "84e04ff9cfb79065"
                 and records[0].get("AssemblyVersion") == "0.0.0.0", "wrong managed assembly identity")
    else:
        _require(data[:7] == b"\x7fELF\x02\x01\x01" and data[16:20] == b"\x03\0\xb7\0", "not arm64 ELF")
    for rel, raw in (("data/RuntimeList.xml", runtime_list), (member, data)):
        _require(_file(root, folder + rel, 32 * MIB).read_bytes() == raw, f"installed member mismatch: {rel}")
    return {"version": version, "repository": repo, "commit": commit, "archiveSha256": digest,
            "runtimeListSha256": _sha(runtime_list), "member": member, "memberSha256": _sha(data),
            "bytes": len(data)}


def _stages(package, lock, managed):
    obj = "work/managed-app/obj/"
    raw = _file(package, obj + "project.assets.json", 4 * MIB).read_bytes()
    project = isolation._load_json_strict(raw, "project.assets.json")["project"]
    frame = project["frameworks"]["net10.0-android"]
    _require(frame["framework"] == "net10.0-android36.0" and "android-arm64" in project["runtimes"]
             and all(f in frame["frameworkReferences"] for _, f in MEMBERS.values()),
             "unexpected restore target or references")
    version = lock["runtimeVersion"]
    for name in (CLR, "Microsoft.NETCore.App.Crossgen2.win-x64"):
        matches = [item["version"] for item in frame["downloadDependencies"]
                   if item["name"].casefold() == name.casefold()]
        _require(matches == [f"[{version}, {version}]"], f"restore mismatch: {name}")
    stages = {"assetsSha256": _sha(raw)}
    for step, expected in (("linked", managed["memberSha256"]), ("R2R", lock["readyToRunSha256"]),
                           ("R2R/shrunk", lock["readyToRunSha256"])):
        file = _file(package, obj + f"Release/net10.0-android/android-arm64/{step}/{DLL}", store.MAX_DLL)
        data = file.read_bytes()
        _require(_sha(data) == expected, f"assembly stage mismatch: {step}")
        stages[step] = {"sha256": expected, "bytes": len(data)}
    return stages


def _application(package, pin, lock):
    _file(package, "receipt.json", MIB)
    receipt = verify_apk._load_receipt(package, pin)
    inputs = receipt["inputs"]
    canonical = json.dumps(inputs, sort_keys=True, allow_nan=False, separators=(",", ":")).encode()
    _require(receipt["language"] == "managed" and _sha(canonical) == receipt["buildId"]
             and HEX.fullmatch(receipt["sdkBuildId"])
             and inputs["languageBuildId"] == receipt["languageBuildId"] == receipt["sdkBuildId"]
             and all(receipt[k] == inputs[k] for k in ("target", "profile", "language", "content"))
             and inputs["tools"]["backend"] == receipt["backend"]
             and inputs["tools"]["dotnetSdk"] == lock["dotnetSdk"], "inconsistent managed build identity")
    apk = _file(package, "app/NovaGame.apk", store.MAX_APK)
    raw = apk.read_bytes()
    _require(_sha(raw) == receipt["files"]["NovaGame.apk"], "APK digest mismatch")
    return receipt, apk, raw


def _contents(apk, raw, receipt, packs, stages):
    with zipfile.ZipFile(io.BytesIO(raw)) as archive:
        entries = isolation._validate_zip_entries(archive, apk.name)
        _require(len(entries) <= 512 and sum(e.file_size for e in entries) <= 256 * MIB, "APK exceeds budget")
        _require(not any(PurePosixPath(e.filename).name.casefold() in
                         {DLL.casefold(), "libnet-android.release.so", "libnet-android.debug.so"}
                         for e in entries), "unexpected second runtime location")
        for package_id, filename in ((HOST, "libmonodroid.so"), (CLR, "libcoreclr.so")):
            member = LIB + filename
            actual = _sha(_member(archive, member, 32 * MIB))
            _require(actual == packs[package_id]["memberSha256"], f"APK runtime mismatch: {member}")
            packs[package_id].update(apkMember=member, apkMemberSha256=actual)
        expanded = store.scan_store(_member(archive, store.STORE, store.MAX_BLOB))
    _require(verify_apk.inspect_apk_contents(apk, receipt)["apkSha256"] == _sha(raw), "APK changed")
    inner = expanded["assemblies"][DLL]
    _require(inner["sha256"] == stages["R2R/shrunk"]["sha256"], "expanded assembly mismatch")
    return {"member": store.STORE, "sha256": expanded["sha256"], "version": expanded["version"],
            "assembly": DLL, "expanded": inner, "findingCount": expanded["findingCount"],
            "findings": expanded["findings"], "scanStatus": expanded["status"]}


def build_isolation_provenance_manifest(report: dict) -> dict:
    """Build a pinned nova.library.runtime_provenance.v1 manifest from a verified shipping report."""
    _require(isinstance(report, dict), "invalid provenance report")
    _require(report.get("status") == "MATCHED", "provenance report status must be MATCHED")
    _require(report.get("profile") == "shipping", "isolation provenance manifest requires shipping profile")
    _require(report.get("language") == "managed", "isolation provenance manifest requires managed language")

    packages = report.get("packages")
    _require(isinstance(packages, dict), "missing packages in provenance report")
    host_pkg = packages.get(HOST)
    clr_pkg = packages.get(CLR)
    _require(isinstance(host_pkg, dict) and isinstance(clr_pkg, dict), "missing Android/CoreCLR package metadata")
    android_version = host_pkg.get("version")
    runtime_version = clr_pkg.get("version")
    _require(isinstance(android_version, str) and bool(android_version.strip()), "missing Android runtime version")
    _require(isinstance(runtime_version, str) and bool(runtime_version.strip()), "missing CoreCLR runtime version")
    managed_pkg = packages.get(MANAGED)
    if isinstance(managed_pkg, dict) and "version" in managed_pkg:
        _require(managed_pkg["version"] == android_version, "inconsistent Android runtime versions")

    monodroid_member = LIB + "libmonodroid.so"
    if "apkMember" in host_pkg:
        _require(host_pkg["apkMember"] == monodroid_member, "unexpected host runtime APK member")
    monodroid_sha = host_pkg.get("apkMemberSha256")
    _require(isinstance(monodroid_sha, str) and HEX.fullmatch(monodroid_sha) is not None,
             "missing libmonodroid.so SHA-256")

    assembly_store = report.get("assemblyStore")
    _require(isinstance(assembly_store, dict), "missing assemblyStore in provenance report")
    _require(assembly_store.get("member") == store.STORE, "unexpected assembly store member")
    _require(assembly_store.get("assembly") == DLL, "unexpected assembly store target assembly")
    store_sha = assembly_store.get("sha256")
    _require(isinstance(store_sha, str) and HEX.fullmatch(store_sha) is not None, "missing assembly store SHA-256")

    expanded = assembly_store.get("expanded")
    _require(isinstance(expanded, dict), "missing expanded assembly metadata")
    expanded_sha = expanded.get("sha256")
    _require(isinstance(expanded_sha, str) and HEX.fullmatch(expanded_sha) is not None,
             "missing expanded assembly SHA-256")

    findings = assembly_store.get("findings")
    _require(isinstance(findings, list), "missing assemblyStore findings")
    if "findingCount" in assembly_store:
        _require(assembly_store["findingCount"] == len(findings), "inconsistent assemblyStore findingCount")

    allowed_locations = {f"{store.STORE}!{DLL}", f"{store.STORE}!{DLL}!pdb"}
    for finding in findings:
        if not isinstance(finding, dict):
            raise ValueError("unexpected non-upstream assembly finding in store")
        loc = finding.get("location")
        rule_id = finding.get("ruleId")
        match = finding.get("match")
        if (
            loc not in allowed_locations
            or rule_id != "LOCAL_WORKSPACE_PATH"
            or not isinstance(match, str)
            or not match.startswith(MANAGED_ALLOWED_PREFIX)
            or ".." in PurePosixPath(match).parts
        ):
            raise ValueError("unexpected non-upstream assembly finding in store")

    return {
        "schema": ISOLATION_MANIFEST_SCHEMA,
        "target": "android",
        "runtimeName": ISOLATION_RUNTIME_NAME,
        "runtimeVersion": f"{android_version} / {runtime_version}",
        "vendor": ISOLATION_VENDOR,
        "files": {
            monodroid_member: {
                "sha256": monodroid_sha,
                "allowedRuleIds": ["LOCAL_WORKSPACE_PATH"],
                "allowedPrefixes": [MONODROID_ALLOWED_PREFIX],
            },
            store.STORE: {
                "sha256": store_sha,
                "allowedRuleIds": ["LOCAL_WORKSPACE_PATH"],
                "allowedPrefixes": [STORE_ALLOWED_PREFIX],
            },
            f"{store.STORE}!{DLL}": {
                "sha256": expanded_sha,
                "allowedRuleIds": ["LOCAL_WORKSPACE_PATH"],
                "allowedPrefixes": [MANAGED_ALLOWED_PREFIX],
            },
        },
    }


def _check_output_path(out_path: Path) -> None:
    _require(isinstance(out_path, Path) and bool(str(out_path)), "invalid isolation manifest output path")
    for parent in reversed(out_path.parents):
        if parent == parent.parent and parent.is_absolute():
            continue
        try:
            parent.lstat()
        except FileNotFoundError:
            continue
        isolation._reject_symlink(parent)
        _require(parent.is_dir(), f"output parent is not a directory: {parent}")
    try:
        out_path.lstat()
    except FileNotFoundError:
        pass
    else:
        isolation._reject_symlink(out_path)
        _require(not out_path.is_dir(), f"output path is a directory: {out_path}")


def _write_isolation_manifest(out_path: Path, manifest: dict) -> dict:
    _check_output_path(out_path)
    raw = (json.dumps(manifest, indent=2, sort_keys=True, allow_nan=False) + "\n").encode("utf-8")
    digest = _sha(raw)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    _check_output_path(out_path)
    out_path.write_bytes(raw)
    _require(_sha(out_path.read_bytes()) == digest, f"short write to {out_path}")
    return {"path": str(out_path), "sha256": digest}


def verify(package: Path, pin: str, sources: Path, sources_pin: str, dotnet_root: Path, package_cache: Path):
    lock = _source_lock(sources, sources_pin)
    receipt, apk, raw = _application(package, pin, lock)
    _workload(dotnet_root, lock)
    packs = {name: _pack(package_cache if name == CLR else dotnet_root, name, lock) for name in MEMBERS}
    stages = _stages(package, lock, packs[MANAGED])
    payload = _contents(apk, raw, receipt, packs, stages)
    return {"schema": "nova.platform.android.runtime_provenance.v1", "status": "MATCHED",
            "deviceExecution": "not_run", "notVerified": ["compilation", "signatures", "release"],
            "receiptPin": pin, "apkSha256": _sha(raw), "buildId": receipt["buildId"],
            "profile": receipt["profile"], "backend": receipt["backend"], "language": "managed",
            "sourcesPin": sources_pin, "manifestSha256": lock["manifestSha256"], "dotnetSdk": lock["dotnetSdk"],
            "manifestBand": lock["manifestBand"], "sdkBuildId": receipt["sdkBuildId"],
            "packages": packs, "assemblyStages": stages, "assemblyStore": payload}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", type=Path, required=True)
    parser.add_argument("--pin", required=True, help="independent app receipt SHA-256")
    parser.add_argument("--sources", nargs=2, metavar=("JSON", "SHA256"), required=True)
    parser.add_argument("--dotnet-root", type=Path, required=True)
    parser.add_argument("--package-cache", type=Path, required=True)
    parser.add_argument("--emit-isolation-manifest", type=Path,
                        help="write a pinned nova.library.runtime_provenance.v1 manifest for shipping isolation")
    args = parser.parse_args(argv)
    try:
        report = verify(args.package, args.pin, Path(args.sources[0]), args.sources[1],
                        args.dotnet_root, args.package_cache)
        if args.emit_isolation_manifest is not None:
            manifest = build_isolation_provenance_manifest(report)
            report["isolationManifest"] = _write_isolation_manifest(args.emit_isolation_manifest, manifest)
    except (ValueError, OSError, TypeError, LookupError, AttributeError, RuntimeError,
            zipfile.BadZipFile, zlib.error, struct.error, EOFError, ET.ParseError, OverflowError) as exc:
        print(json.dumps({"status": "REJECTED", "error": str(exc)}))
        return 1
    print(json.dumps(report, sort_keys=True, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
