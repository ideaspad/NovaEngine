"""LBPORT-04 offline verification of a pinned run_android.py Debug build.

Inspect the signed APK and compare the uncompressed Debug store with local
build outputs. Never install the APK, execute its code or invoke adb.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import sys
import zipfile
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "audit"))
import check_shipping_isolation as isolation


MIB = 1 << 20
STORE = "libassemblies.arm64-v8a.blob.so"
TRANSPORT = "libnova_transport.so"
ABI = "arm64-v8a"
OBJ = "android/obj/Debug/net10.0-android/android-arm64"
EXPORTS = {"NovaProbe" + s for s in ("Batch", "Close", "Dispatch", "Layout", "Open", "Vector")}
RUNTIME_FILES = {
    "runtimes/android-arm64/native/libcoreclr.so": "libcoreclr.so",
    "runtimes/android-arm64/native/libnet-android.debug.so": "libmonodroid.so",
    "runtimes/android/lib/net10.0/Mono.Android.Runtime.dll": "Mono.Android.Runtime.dll",
}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def file_hash(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def checked_file(root, relative, limit):
    # Only fixed relative names or directory entries below the selected run.
    isolation._reject_symlink(root)
    path = root
    for part in Path(relative).parts:
        path = path / part
        isolation._reject_symlink(path)
    require(path.is_file() and 0 < path.stat().st_size <= limit, f"invalid input: {path}")
    return path


def receipt(root, pin):
    raw = checked_file(root, "build.json", MIB).read_bytes()
    require(digest(raw) == pin, "build.json pin mismatch")
    doc = isolation._load_json_strict(raw, "build.json")
    require(isinstance(doc, dict) and set(doc) == {"package", "apk", "bytes", "sha256", "native"},
            "invalid probe receipt")
    package = doc["package"]
    require(re.fullmatch(r"org\.novaengine\.lbport04\.run[0-9a-f]{12}", package), "wrong probe package")
    apk_name = f"android/bin/Debug/net10.0-android/android-arm64/{package}-Signed.apk"
    require(doc["apk"] == apk_name, "unexpected signed APK path")
    apk = checked_file(root, apk_name, 128 * MIB)
    native = checked_file(root, f"{ABI}/{TRANSPORT}", 32 * MIB)
    require(type(doc["bytes"]) is int and apk.stat().st_size == doc["bytes"] and
            file_hash(apk) == doc["sha256"], "APK size or digest mismatch")
    require(file_hash(native) == doc["native"], "transport digest mismatch")
    return doc, apk, native


def elf_loads(data):
    """Check both p_align and the actual file/virtual offsets, separately from zipalign."""
    require(len(data) >= 64 and data[:7] == b"\x7fELF\x02\x01\x01" and
            struct.unpack_from("<HHI", data, 16) == (3, 183, 1), "expected ARM64 ELF64 DSO")
    table, = struct.unpack_from("<Q", data, 32)
    stride, count = struct.unpack_from("<HH", data, 54)
    require(stride == 56 and 0 < count <= 128 and 64 <= table <= len(data) - count * stride,
            "invalid program headers")
    loads = []
    for i in range(count):
        kind, _, offset, addr, _, size, mem, align = struct.unpack_from("<II6Q", data, table + i * stride)
        if kind == 1:
            require(size <= mem and offset + size <= len(data), "invalid PT_LOAD extent")
            require(align >= 16384 and align & (align - 1) == 0 and (addr - offset) % align == 0,
                    "invalid PT_LOAD alignment")
            loads.append(align)
    require(loads, "missing PT_LOAD")
    return loads


def payload(data):
    """The Debug ELF exceeds the shipping reader's cap. Locate its named section."""
    table, = struct.unpack_from("<Q", data, 40)
    stride, count, names = struct.unpack_from("<HHH", data, 58)
    require(stride == 64 and 0 < names < count <= 128 and 64 <= table <= len(data) - count * stride,
            "invalid section table")
    sections = [struct.unpack_from("<IIQQQQ", data, table + i * stride) for i in range(count)]
    _, kind, _, _, off, size = sections[names]
    require(kind == 3 and 0 < size <= 65536 and off + size <= len(data), "invalid section names")
    strings = data[off:off + size]
    other = [(0, 64), (table, table + count * stride)]
    found = []
    for name, kind, _, _, off, size in sections:
        end = strings.find(b"\0", name)
        require(end >= name, "bad section name")
        if strings[name:end] == b"payload":
            require(kind == 1 and size >= 20 and off + size <= len(data), "bad payload section")
            found.append((off, off + size))
        elif kind != 8 and size:
            require(off + size <= len(data), "truncated section")
            other.append((off, off + size))
    require(len(found) == 1, "expected one payload section")
    start, end = found[0]
    require(all(end <= a or start >= b for a, b in other), "overlapping payload")
    return memoryview(data)[start:end]


def assemblies(data):
    """SDK 36.1 ARM64 XABA v3. Each DLL has an empty .ni.dll slot and optional portable PDB."""
    magic, version, count, keys, index_size = struct.unpack_from("<4s4I", data)
    require(magic == b"XABA" and version == 0x80010003 and 0 < count <= 2048 and count % 2 == 0
            and keys == 2 * count and index_size == 13 * keys, "unexpected XABA header")
    descriptors = 20 + index_size
    cursor = descriptors + 28 * count
    require(cursor <= len(data), "truncated XABA tables")
    refs = [0] * count
    previous = -1
    for i in range(keys):
        key, entry, ignored = struct.unpack_from("<QIB", data, 20 + 13 * i)
        require(key > previous and entry < count and ignored == entry % 2, "invalid XABA index")
        refs[entry] += 1
        previous = key
    require(all(n == 2 for n in refs), "incomplete XABA index")
    names = []
    for i in range(count):
        size, = struct.unpack_from("<I", data, cursor)
        cursor += 4
        require(0 < size <= 256 and cursor + size <= len(data), "bad XABA name length")
        name = bytes(data[cursor:cursor + size]).decode("ascii")
        require(re.fullmatch(r"\w[\w.-]*\.dll", name), "bad XABA name")
        if i % 2:
            require(name == names[-1][:-4] + ".ni.dll", "bad .ni.dll slot")
        names.append(name)
        cursor += size
    require(len(set(n.casefold() for n in names)) == count, "duplicate assembly")
    result = {}
    for i in range(0, count, 2):
        slot, off, size, pdb, debug_size, *unused = struct.unpack_from("<14I", data, descriptors + 28 * i)
        require(slot == i // 2 and not any(unused), "invalid XABA descriptor")
        require(off == cursor and 64 <= size <= len(data) - cursor and data[off:off + 2] == b"MZ",
                "invalid uncompressed DLL")
        cursor += size
        result[names[i]] = digest(data[off:cursor])
        if debug_size:
            require(pdb == cursor and 4 <= debug_size <= len(data) - cursor and data[pdb:pdb + 4] == b"BSJB",
                    "invalid portable PDB")
            cursor += debug_size
            result[names[i][:-4] + ".pdb"] = digest(data[pdb:cursor])
        else:
            require(not pdb, "unexpected PDB offset")
    require(cursor == len(data), "unclaimed XABA bytes")
    return result


def check_stages(root, files):
    required = {"NovaAndroid.dll", "NovaAndroid.pdb", "Mono.Android.Runtime.dll",
                "Mono.Android.dll", "System.Private.CoreLib.dll"}
    require(required <= files.keys(), "missing managed probe or runtime")
    stage = f"{OBJ}/android/assets/{ABI}"
    checked_file(root, stage + "/NovaAndroid.dll", MIB * 64)
    names = {p.name for p in (root / stage).iterdir() if p.suffix.lower() in (".dll", ".pdb")}
    require(names == files.keys(), "staged DLL/PDB inventory mismatch")
    for name in sorted(names):
        staged = checked_file(root, f"{stage}/{name}", 64 * MIB)
        require(file_hash(staged) == files[name], f"assembly store mismatch: {name}")
    for name in ("NovaAndroid.dll", "NovaAndroid.pdb"):
        require(file_hash(checked_file(root, f"{OBJ}/{name}", 64 * MIB)) == files[name],
                f"compiler output mismatch: {name}")


def inspect_apk(apk, native_pin):
    libraries, loads, files = {}, {}, {}
    with zipfile.ZipFile(apk) as archive:
        entries = archive.infolist()
        names = {i.filename.casefold() for i in entries}
        require(len(entries) == len(names) <= 1024 and sum(i.file_size for i in entries) <= 256 * MIB,
                "duplicate or oversized APK inventory")
        require({"AndroidManifest.xml", "classes.dex"} <= set(archive.namelist()) and
                not any(n.startswith(("assets/p/", "assets/q/")) for n in names), "wrong APK profile")
        for item in entries:
            if not item.filename.casefold().startswith("lib/"):
                continue
            require(re.fullmatch(r"lib/arm64-v8a/[\w.-]+\.so", item.filename)
                    and item.file_size <= 192 * MIB, "wrong ABI or library entry")
            name = item.filename.split("/")[-1]
            data = archive.read(item)
            loads[name] = elf_loads(data)
            libraries[name] = digest(data)
            if name == STORE:
                files = assemblies(payload(data))
        require({TRANSPORT, STORE, "libcoreclr.so", "libmonodroid.so"} <= libraries.keys()
                and "libnova_android_host.so" not in libraries, "missing probe libraries or mixed host")
        require(libraries[TRANSPORT] == native_pin, "packaged transport mismatch")
    return libraries, loads, files


def runtime_inputs(packs, libraries, files):
    if not packs:
        return None
    matched = {}
    for name, pin in packs:
        path = Path(name)
        require(file_hash(path) == pin, f"runtime archive pin mismatch: {path.name}")
        with zipfile.ZipFile(path) as archive:
            candidates = [i for i in archive.infolist() if i.filename in RUNTIME_FILES]
            require(len(candidates) == 1 and candidates[0].file_size <= 64 * MIB, "unexpected runtime archive")
            item = candidates[0]
            key = RUNTIME_FILES[item.filename]
            require(key not in matched and digest(archive.read(item)) == (files | libraries)[key],
                    f"runtime bytes mismatch: {key}")
            matched[key] = pin
    require(set(matched) == set(RUNTIME_FILES.values()), "expected all three runtime archives")
    return matched


def tool(*args):
    proc = subprocess.run(list(map(str, args)), stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          timeout=90, encoding="utf-8", errors="replace")
    require(proc.returncode == 0, f"{Path(args[0]).name} rejected input: {proc.stderr[:512]}")
    return proc.stdout


def check_tools(apk, native, package, build_tools, java, ndk):
    llvm = ndk / "toolchains/llvm/prebuilt/windows-x86_64/bin"
    signature = tool(java / "bin/java.exe", "-XX:-UsePerfData", "-jar", build_tools / "lib/apksigner.jar",
                     "verify", "--verbose", "--print-certs", apk).splitlines()
    require("Verified using v3 scheme (APK Signature Scheme v3): true" in signature
            and "Number of signers: 1" in signature
            and any(line.startswith("Signer #1 certificate DN: CN=Android Debug,") for line in signature),
            "expected single v3 Debug signature")
    certificates = [s.split(": ")[-1] for s in signature if s.startswith("Signer #1 certificate SHA-256 digest: ")]
    require(len(certificates) == 1 and re.fullmatch("[0-9a-f]{64}", certificates[0]), "missing signer digest")
    tool(build_tools / "zipalign.exe", "-c", "-P", "16", "4", apk)
    manifest = tool(build_tools / "aapt2.exe", "dump", "badging", apk).splitlines()
    require({"minSdkVersion:'29'", "targetSdkVersion:'36'", "application-debuggable",
             "native-code: 'arm64-v8a'"} <= set(manifest)
            and any(line.startswith(f"package: name='{package}' ") for line in manifest)
            and any(line.startswith("launchable-activity: name='org.novaengine.lbport04.MainActivity'")
                    for line in manifest), "wrong Android probe manifest")
    dynamic = tool(llvm / "llvm-readelf.exe", "-d", native)
    needed = sorted(re.findall(r"Shared library: \[([^\]]+)\]", dynamic))
    require(needed == ["libc.so", "libdl.so", "libm.so"] and f"Library soname: [{TRANSPORT}]" in dynamic,
            "unexpected transport dependencies or SONAME")
    exports = tool(llvm / "llvm-nm.exe", "-D", "--defined-only", native).splitlines()
    require(len(exports) == len(EXPORTS) and {s.split()[-1] for s in exports if " T " in s} == EXPORTS,
            "unexpected transport exports")
    return {"signerSha256": certificates[0], "signatureV3": True, "zipalign16K": True,
            "needed": needed, "exports": sorted(EXPORTS)}


def verify(run, pin, build_tools, java, ndk, runtime=None):
    doc, apk, native = receipt(run, pin)
    tools = check_tools(apk, native, doc["package"], build_tools, java, ndk)
    libraries, loads, files = inspect_apk(apk, doc["native"])
    check_stages(run, files)
    sources = runtime_inputs(runtime, libraries, files)
    require(receipt(run, pin)[0] == doc, "probe changed during verification")
    return {"status": "PASSED_OFFLINE_ONLY", "deviceExecution": "not_run", "buildPin": pin,
            "build": doc, "tools": tools, "libraries": libraries, "loadAlignments": loads,
            "assemblies": files, "runtimeArchivePins": sources}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("run", "build-tools", "java", "ndk"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--pin", required=True, help="independently recorded SHA-256 of build.json")
    parser.add_argument("--runtime", action="append", nargs=2, metavar=("NUPKG", "SHA256"),
                        help="supply all three pinned upstream runtime packages for byte comparisons")
    args = parser.parse_args(argv)
    try:
        report = verify(**vars(args))
    except (ValueError, OSError, TypeError, RuntimeError, subprocess.TimeoutExpired, EOFError,
            zipfile.BadZipFile, zlib.error, struct.error, isolation.AuditInputError) as exc:
        print(json.dumps({"status": "REJECTED", "deviceExecution": "not_run", "error": str(exc)}))
        return 1
    print(json.dumps(report, sort_keys=True, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
