"""Build and check Android game archives from an export and its linked NDK shell."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
import zipfile


ENGINE = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ENGINE / "tools/project_builder"))
from build_native import official_spine_required, unique, verify_inputs
from nova_builder.toolchain_lock import SPINE_COMMIT, SPINE_CPP_SHA256, SPINE_LICENSE_SHA256

LIB = "libnova_android_shell.so"
JAVA = "java/com/novaengine/game/GameActivity.java"
FILES = ("AndroidManifest.xml", "build.gradle", "settings.gradle", "gradle.properties", JAVA)
STORE_PASS = "NOVA_ANDROID_STORE_PASSWORD"
KEY_PASS = "NOVA_ANDROID_KEY_PASSWORD"
JNI_PREFIX = "Java_com_novaengine_game_GameActivity_"
# The native symbols are not overloaded. Check Java return and argument types
# as well, since the short exported names carry no signature information.
JNI_METHODS = {
    "boot": "boolean long String String",
    "updateInsets": "int long int int float int int int int",
    "attachSurface": "int long Surface int int float int int int int",
    "detach": "void long",
    "shutdown": "void long",
    "lifecycle": "boolean long boolean boolean",
    "frame": "int long long",
    "touch": "boolean long int int float float long",
    "key": "boolean long int boolean boolean int long",
    "back": "boolean long",
    "textGeneration": "long long",
    "textCaret": "boolean long long float[]",
    "editOperation": "int long long int byte[]",
}


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def load(path: Path):
    return json.loads(path.read_text(encoding="utf-8"))


def checked(root: Path, name: str, expected: str) -> bytes:
    path = (root / name).resolve()
    require(path.is_relative_to(root.resolve()), "path escapes package")
    data = path.read_bytes()
    require(digest(data) == expected, f"SHA-256 mismatch for {name}")
    return data


def validate_activity(source: bytes):
    declarations = re.findall(r"\bstatic\s+native\s+(\w+)\s+(\w+)\s*\(([^)]*)\)\s*;",
                              source.decode("utf-8"))
    methods = {}
    for result, name, params in declarations:
        arguments = [arg.split() for arg in params.split(",")]
        require(name not in methods and all(len(arg) == 2 for arg in arguments),
                f"invalid GameActivity JNI declaration {name}")
        methods[name] = " ".join([result, *(arg[0] for arg in arguments)])
    require(methods == JNI_METHODS, "GameActivity JNI declarations differ from native shell contract")


def validate_jni_exports(symbols: str):
    exported = set(re.findall(r"\bFUNC\s+GLOBAL\s+DEFAULT\s+\d+\s+" + JNI_PREFIX + r"(\w+)\s*$",
                              symbols, re.M))
    require(exported == set(JNI_METHODS), "unexpected exported GameActivity JNI methods: "
            + ", ".join(sorted(exported ^ set(JNI_METHODS))))


def inputs(export: Path, package: Path, backend: str, trusted_key: str):
    identity = verify_inputs(export, package, trusted_key)
    meta = load(export / "build-manifest.json")
    warm = meta["prewarmManifest"]
    require(backend in ("Vulkan", "GLES3") and
            identity["target"] == warm["target"] == "android" and
            identity["backend"] == warm["backendType"] == backend, "graphic profile mismatch")
    build = identity["buildId"]
    files = {a["path"]: a["sha256"] for a in meta["artifacts"]}
    require(len(files) == len(meta["artifacts"]), "duplicate exported artifacts")
    base = f"shaders/android/{backend}/"
    require(warm["path"] == base + "pso_prewarm.json", "prewarm manifest mismatch")
    require(all(not name.startswith("shaders/") or name.startswith(base) for name in files),
            "another graphics profile is present")
    prewarm = checked(export, warm["path"], identity["prewarm"])
    shaders = [name for name in files if name.startswith(base) and name.endswith(".nvsh")]
    require(len(shaders) == 1, "expected one built-in NVSH")
    nvsh = checked(export, shaders[0], identity["nvsh"])
    sources = {name: checked(export, name, files[name]) for name in FILES}
    validate_activity(sources["java/com/novaengine/game/GameActivity.java"])
    require(f"def backend = '{backend}'".encode() in sources["build.gradle"] and
            build.encode() in sources["AndroidManifest.xml"], "Android template identity mismatch")
    require(digest((export / "build-manifest.json").read_bytes()) == identity["manifestSha256"],
            "manifest changed during verification")
    return meta, sources, prewarm, nvsh


def validate_elf(data: bytes, backend: str, dynamic: str, prewarm: bytes, nvsh: bytes):
    require(len(data) >= 64 and data[:6] == b"\x7fELF\x02\x01" and data[16:20] == b"\x03\x00\xb7\x00",
            "expected arm64-v8a ELF shared library")
    needed = set(re.findall(r"Shared library: \[([^]]+)]", dynamic))
    expected = {"libvulkan.so"} if backend == "Vulkan" else {"libGLESv3.so", "libEGL.so"}
    drivers = needed & {"libvulkan.so", "libGLESv3.so", "libGLESv2.so", "libEGL.so"}
    require(drivers == expected and "libc++_shared.so" not in needed, "wrong native dependencies")
    for legacy in ("attach", "editing", "text"):
        require((JNI_PREFIX + legacy).encode() + b"\0" not in data, f"legacy game JNI entry {legacy}")
    for entry in JNI_METHODS:
        require((JNI_PREFIX + entry).encode() + b"\0" in data,
                f"missing game JNI entry {entry}")
    require(nvsh in data and prewarm in data, "linked game shader bytes do not match this export")
    return sorted(needed)


def audit_archive(path: Path, expected: str):
    bundle = path.suffix == ".aab"
    prefix = "base/" if bundle else ""
    name = prefix + "lib/arm64-v8a/" + LIB
    with zipfile.ZipFile(path) as z:
        names = z.namelist()
        require(len(set(names)) == len(names) and z.testzip() is None, "invalid or duplicate archive entries")
        require([n for n in names if n.endswith(".so")] == [name], "unexpected native libraries")
        require(digest(z.read(name)) == expected, "native library differs from packaged input")
        dex = "base/dex/classes.dex" if bundle else "classes.dex"
        require(b"Lcom/novaengine/game/GameActivity;" in z.read(dex), "game activity absent from DEX")
    return digest(path.read_bytes())


def apk_features(tree: str):
    """Read aapt dump xmltree. Its badging summary loses the GLES required flag."""
    features = []
    current = None
    for line in tree.splitlines():
        line = line.strip()
        if line.startswith("E: "):
            current = None
            if line.split()[1] == "uses-feature":
                current = {}
                features.append(current)
        elif current is not None:
            attr = re.match(r'A: android:(\w+)\(0x[\da-f]+\)=(?:"([^"]*)"|\(type 0x[\da-f]+\)(0x[\da-f]+))', line)
            if attr:
                name, text, number = attr.groups()
                require(name not in current, "duplicate feature attribute")
                current[name] = text if text is not None else number
    return features


def bundle_features(xml: str):
    namespace = "{http://schemas.android.com/apk/res/android}"
    return [{key[len(namespace):]: value for key, value in item.attrib.items() if key.startswith(namespace)}
            for item in ET.fromstring(xml).findall("uses-feature")]


def validate_features(features, backend: str):
    require(backend in ("Vulkan", "GLES3"), "unexpected graphics backend")
    expected = {"Vulkan": 0x00401000, "GLES3": 0x00030000}
    found = set()
    for feature in features:
        name = feature.get("name", "")
        if name == "android.hardware.vulkan.version":
            kind, key = "Vulkan", "version"
            require("glEsVersion" not in feature, "mixed Vulkan and GLES declaration")
        elif "glEsVersion" in feature:
            kind, key = "GLES3", "glEsVersion"
            require(not name, "named GLES declaration")
        else:
            require(not name.startswith("android.hardware.vulkan.") or
                    feature.get("required") in ("false", "0x0"), "extra Vulkan hardware requirement")
            continue
        require(kind not in found, f"duplicate {kind} feature")
        found.add(kind)
        require(int(feature.get(key, "0"), 0) == expected[kind], f"wrong {kind} manifest version")
        flags = ("true", "0xffffffff") if backend == kind else ("false", "0x0")
        require(feature.get("required") in flags, f"wrong {kind} required flag")
    require(found == set(expected), "missing graphics feature")


def one(directory, pattern):
    matches = list(directory.glob(pattern))
    require(len(matches) == 1, f"expected one {pattern} under {directory}")
    return matches[0]


def command_output(cmd, project, env, log):
    # The JVM writes JAVA_TOOL_OPTIONS notices to stderr. Keep diagnostics
    # in the audit log without injecting them into bundletool's XML stream.
    proc = subprocess.run(list(map(str, cmd)), cwd=project, env=env, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, text=True, errors="replace")
    with log.open("a", encoding="utf-8") as stream:
        stream.write(" ".join(map(str, cmd)) + "\n" + proc.stdout + "\n")
        if proc.stderr:
            stream.write("[stderr]\n" + proc.stderr + "\n")
    require(proc.returncode == 0, f"{cmd[0]} failed ({proc.returncode}), see {log}")
    return proc.stdout


def verify_native_receipt(path, meta, backend, manifest_sha, binary_sha):
    locked = "toolchainLockSha256" in meta
    official = official_spine_required(meta)
    if path is None:
        require(not locked and not official, "locked or official Spine packages require --native-build native_build.json")
        return None
    report_bytes = path.read_bytes()
    report = json.loads(report_bytes, object_pairs_hook=unique)
    require(report.get("target") == "android" and report.get("backend") == backend
            and report.get("binarySha256") == binary_sha and report.get("manifestSha256") == manifest_sha
            and all(report.get(k) == meta[k] for k in ("buildId", "nativePackageSha256")),
            "native compilation receipt does not match this Android package")
    require(report.get("nativeInputsVerified") is locked
            and all(report.get(k) == meta.get(k) for k in ("toolchainLockSha256", "toolchainTarget")),
            "native compilation receipt differs from the signed toolchain lock")
    if official:
        require(report.get("requireOfficialSpineVendor") is True
                and report.get("spineVendorCommit") == SPINE_COMMIT
                and report.get("spineCppSha256") == SPINE_CPP_SHA256
                and report.get("spineLicenseSha256") == SPINE_LICENSE_SHA256,
                "native compilation receipt differs from P03 official Spine admission")
    return digest(report_bytes)


def run(args):
    output = args.output.resolve()
    require(not output.is_relative_to(ENGINE) and not output.exists(), "use a fresh output directory outside engine")
    meta, sources, prewarm, nvsh = inputs(args.export, args.native_package, args.backend, args.trusted_public_key)
    manifest_sha = digest((args.export / "build-manifest.json").read_bytes())
    input_sha = digest(args.shell.read_bytes())
    native_report_sha = verify_native_receipt(args.native_build, meta, args.backend, manifest_sha, input_sha)
    project = output / "project"
    project.mkdir(parents=True)
    passwords = {key: os.environ[key] for key in (STORE_PASS, KEY_PASS)}
    require(all(v and not re.search(r"[\r\n]", v) for v in passwords.values()), "invalid signing environment")
    clean_env = {k: v for k, v in os.environ.items() if k not in passwords}
    jdk = Path(clean_env["JAVA_HOME"]) / "bin"
    sdk = Path(clean_env["ANDROID_HOME"]) / "build-tools/34.0.0"
    llvm = one(Path(clean_env["ANDROID_NDK_HOME"]) / "toolchains/llvm/prebuilt", "*") / "bin"
    bundletool = [jdk / "java", "-jar", clean_env["NOVA_ANDROID_BUNDLETOOL"]]
    apksigner = [jdk / "java", "-jar", sdk / "lib/apksigner.jar"]
    keystore = args.keystore.resolve(strict=True)
    log = output / "commands.log"

    def command(*cmd, secret=False):
        return command_output(cmd, project, os.environ if secret else clean_env, log)

    for name, data in sources.items():
        (project / name).parent.mkdir(parents=True, exist_ok=True)
        (project / name).write_bytes(data)
    (project / "gradle").mkdir()
    shutil.copyfile(clean_env["NOVA_ANDROID_VERIFICATION"], project / "gradle/verification-metadata.xml")
    shell = project / "jniLibs/arm64-v8a" / LIB
    shell.parent.mkdir(parents=True)
    command(llvm / "llvm-strip", "--strip-unneeded", "-o", shell, args.shell.resolve(strict=True))
    require(digest(args.shell.read_bytes()) == input_sha, "native shell changed during strip")
    binary = shell.read_bytes()
    require(b"Native package SHA256=" + meta["nativePackageSha256"].encode() in binary,
            "linked package identity differs from signed manifest")
    needed = validate_elf(binary, args.backend, command(llvm / "llvm-readelf", "-d", shell), prewarm, nvsh)
    validate_jni_exports(command(llvm / "llvm-readelf", "--dyn-syms", "--wide", shell))
    sha = digest(binary)
    gradle = Path(clean_env["GRADLE_HOME"]) / "bin" / ("gradle.bat" if os.name == "nt" else "gradle")
    command(gradle, "--offline", "--no-daemon", "--max-workers", "2", "--console", "plain",
            "--dependency-verification", "strict", "assembleRelease", "bundleRelease")
    apk = output / "game.apk"
    aab = output / "game.aab"
    universal = output / "universal.apk"
    apks = output / "game.apks"
    generated = project / "build/outputs"
    unsigned = one(generated / "apk/release", "*-unsigned.apk")
    command(*apksigner, "sign", "--ks", keystore, "--ks-key-alias", args.alias, "--ks-pass", "env:" + STORE_PASS,
            "--key-pass", "env:" + KEY_PASS, "--out", apk, unsigned, secret=True)
    signer = [jdk / "jarsigner", "-keystore", keystore, "-storepass:env", STORE_PASS]
    command(*signer, "-keypass:env", KEY_PASS, "-signedjar", aab,
            one(generated / "bundle/release", "*.aab"), args.alias, secret=True)
    command(*signer, "-verify", "-strict", aab, args.alias, secret=True)
    command(*bundletool, "validate", "--bundle=" + str(aab))
    manifest = command(*bundletool, "dump", "manifest", "--bundle=" + str(aab), "--module=base")
    validate_features(bundle_features(manifest), args.backend)
    # bundletool accepts password files. Do not put plaintext credentials in command lines or logs.
    with tempfile.TemporaryDirectory() as tmp:
        store = Path(tmp) / "store"
        key = Path(tmp) / "key"
        store.write_bytes(passwords[STORE_PASS].encode())
        key.write_bytes(passwords[KEY_PASS].encode())
        command(*bundletool, "build-apks", "--mode=universal", "--bundle=" + str(aab),
                "--output=" + str(apks), "--ks=" + str(keystore), "--ks-key-alias=" + args.alias,
                "--ks-pass=file:" + str(store), "--key-pass=file:" + str(key))
    with zipfile.ZipFile(apks) as z:
        universal.write_bytes(z.read("universal.apk"))
    cert = output / "signer.der"
    command(jdk / "keytool", "-exportcert", "-keystore", keystore, "-alias", args.alias,
            "-storepass:env", STORE_PASS, "-file", cert, secret=True)
    fingerprint = digest(cert.read_bytes())
    app = "com.novaengine.game.g" + digest(meta["gameId"].encode())[:24]
    for path in (apk, universal):
        report = command(*apksigner, "verify", "--verbose", "--print-certs", path)
        require(re.findall(r"Signer #\d+ certificate SHA-256 digest: (\w+)", report) == [fingerprint],
                f"wrong signer for {path.name}")
        command(sdk / "zipalign", "-c", "4", path)
        tree = command(sdk / "aapt", "dump", "xmltree", path, "AndroidManifest.xml")
        validate_features(apk_features(tree), args.backend)
        badging = command(sdk / "aapt", "dump", "badging", path)
        require(f"package: name='{app}'" in badging and "sdkVersion:'29'" in badging and
                "targetSdkVersion:'34'" in badging and "application-debuggable" not in badging and
                "launchable-activity: name='com.novaengine.game.GameActivity'" in badging, "unexpected APK manifest")
    result = {
        "backend": args.backend, "buildId": meta["buildId"], "profile": meta["profile"],
        "manifestSha256": manifest_sha, "binarySha256": input_sha,
        "nativeBuildSha256": native_report_sha, "toolchainLockSha256": meta.get("toolchainLockSha256"),
        "nativePackageSha256": meta["nativePackageSha256"], "releaseApproved": False,
        "applicationId": app, "signerSha256": fingerprint, "needed": needed, "shellSha256": sha,
        "prewarmSha256": digest(prewarm), "nvshSha256": digest(nvsh), "deviceTested": False,
        "archives": {path.name: audit_archive(path, sha) for path in (apk, aab, universal)},
        "apksSha256": digest(apks.read_bytes()),
    }
    (output / "audit.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--backend", choices=["Vulkan", "GLES3"], required=True)
    parser.add_argument("--alias", required=True)
    parser.add_argument("--trusted-public-key", required=True, help="Ed25519 export verification key, hex")
    parser.add_argument("--native-build", type=Path, help="native_build.json required for locked or official Spine exports")
    for flag in ("export", "native-package", "shell", "output", "keystore"):
        parser.add_argument("--" + flag, type=Path, required=True)
    try:
        print(json.dumps(run(parser.parse_args()), indent=2))
    except (ValueError, KeyError, OSError, zipfile.BadZipFile) as error:
        sys.exit(f"Android packaging failed: {error}")
