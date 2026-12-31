"""RFPORT-02-PREP. Offline Windows build of an isolated Android CoreCLR probe."""
from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import struct
import subprocess
import sys
import xml.etree.ElementTree as ET
import zipfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / "startup"))
from run import (POINTS, ROOT, SDK, SOURCE, Run, digest, pipe, require, seal, snapshot)

APP = ROOT / "probes/refactor/targets/android"
COMPONENT = "org.novaengine.rfport02.MainActivity"
FIXED = ("Host.dll", "Binding.dll", "scores.json", "baseline/Rule.dll",
         "baseline/manifest.json", "baseline/manifest.sig")
BCL_ROOTS = {"System.Private.CoreLib", "System.Runtime", "System.Runtime.Loader", "System.Security.Cryptography",
             "System.Text.Json", "System.Reflection.Metadata", "System.Collections.Immutable", "System.Collections",
             "System.Linq", "System.Memory", "System.Runtime.InteropServices", "System.Text.Encoding.Extensions",
             "System.Threading", "System.Threading.Thread"}


def managed_assemblies(blob):
    # Only the ARM64 ELF / XABA layout emitted by the pinned 36.1.2 workload.
    # A name in the store without a nonempty descriptor is not an assembly.
    require(blob[:6] == b"\x7fELF\x02\x01" and blob[18:20] == b"\xb7\0", "assembly store ELF")
    offset, = struct.unpack_from("<Q", blob, 40)
    stride, count, strings = struct.unpack_from("<HHH", blob, 58)
    require(stride == 64 and strings < count and offset + count * stride <= len(blob), "ELF sections")
    sections = [struct.unpack_from("<IIQQQQIIQQ", blob, offset + i * stride) for i in range(count)]
    names = sections[strings]
    labels = blob[names[4]:names[4] + names[5]]
    data = [s for s in sections if labels[s[0]:].startswith(b"payload\0")]
    require(len(data) == 1 and data[0][4] + data[0][5] <= len(blob), "assembly store payload")
    store = memoryview(blob)[data[0][4]:data[0][4] + data[0][5]]
    magic, version, entries, indexes, size = struct.unpack_from("<4s4I", store)
    require(magic == b"XABA" and version == 0x80010003 and 0 < entries < 4096
            and indexes == 2 * entries and size == 13 * indexes, "unsupported assembly store")
    descriptors = 20 + size
    cursor = descriptors + 28 * entries
    names, first = set(), len(store)
    for i in range(entries):
        length, = struct.unpack_from("<I", store, cursor)
        cursor += 4
        require(0 < length <= 512 and cursor + length <= len(store), "assembly name")
        name = bytes(store[cursor:cursor + length]).decode("utf-8")
        cursor += length
        _, start, length = struct.unpack_from("<III", store, descriptors + 28 * i)
        if start == length == 0:
            continue
        require(start > 0 and length > 12 and start + length <= len(store)
                and store[start:start + 4] == b"XALZ" and name not in names, "assembly descriptor")
        first = min(first, start)
        names.add(name)
    require(cursor == first, "assembly name table boundary")
    return names


def require_roots(assemblies):
    missing = sorted(name + ".dll" for name in BCL_ROOTS if name + ".dll" not in assemblies)
    require(not missing, f"missing Android framework assemblies {missing}")


def inspect_apk(apk, fixed):
    with zipfile.ZipFile(apk) as archive:
        names = archive.namelist()
        require(len(names) == len(set(names)), "duplicate APK member")
        assets = {name for name in names if name.startswith("assets/fixed/")}
        require(assets == {"assets/fixed/" + file + ".bin" for file in FIXED}, "unexpected client assets")
        for file in FIXED:
            require(archive.read("assets/fixed/" + file + ".bin") == (fixed / file).read_bytes(),
                    f"asset mismatch: {file}")
        runtime = archive.read("lib/arm64-v8a/libcoreclr.so")
        require(runtime[:4] == b"\x7fELF" and runtime[18:20] == b"\xb7\0", "expected ARM64 CoreCLR")
        require_roots(managed_assemblies(archive.read("lib/arm64-v8a/libassemblies.arm64-v8a.blob.so")))
        return hashlib.sha256(runtime).hexdigest()


def android_tools(apk, package, sdk, java, env):
    tools = sdk / "build-tools/36.0.0"

    def output(*args):
        return subprocess.check_output(args, env=env, encoding="utf-8", errors="replace", timeout=90)

    signed = output(java / "bin/java.exe", "-XX:-UsePerfData", "-jar", tools / "lib/apksigner.jar",
                    "verify", "--verbose", "--print-certs", apk)
    cert = re.findall(r"Signer #1 certificate SHA-256 digest: ([0-9a-f]{64})", signed)
    require("Verified using v3 scheme (APK Signature Scheme v3): true" in signed and
            "Number of signers: 1" in signed and len(cert) == 1, "APK signature")
    output(tools / "zipalign.exe", "-c", "-P", "16", "4", apk)
    badging = output(tools / "aapt2.exe", "dump", "badging", apk)
    require({"minSdkVersion:'29'", "targetSdkVersion:'36'", "application-debuggable",
             "native-code: 'arm64-v8a'"} <= set(badging.splitlines()) and
            f"package: name='{package}' " in badging and f"launchable-activity: name='{COMPONENT}'" in badging,
            f"unexpected manifest: {badging}")
    permissions = output(tools / "aapt2.exe", "dump", "permissions", apk)
    require("android.permission.INTERNET" not in permissions, f"network permission: {permissions}")
    return dict(certificate=cert[0], signatureV3=True, zipalign16K=True, internetPermission=False)


class AndroidBuild(Run):
    def configure(self, args):
        self.sdk, self.java, self.ndk = args.sdk.resolve(), args.java.resolve(), args.ndk.resolve()
        self.package = "org.novaengine.rfport02.run" + secrets.token_hex(8)
        self.env.update(DOTNET_ROOT=str(args.dotnet.parent), DOTNET_ROOT_X64=str(args.dotnet.parent),
                        JAVA_HOME=str(self.java), ANDROID_SDK_ROOT=str(self.sdk), ANDROID_HOME=str(self.sdk),
                        ANDROID_NDK_HOME=str(self.ndk), RestoreSources=str(args.feed.resolve()), NuGetAudit="false",
                        JAVA_TOOL_OPTIONS=f'-Duser.home="{self.out / "home"}"')
        for key in ("USERPROFILE", "LOCALAPPDATA", "APPDATA", "DOTNET_CLI_HOME", "ANDROID_USER_HOME",
                    "NUGET_HTTP_CACHE_PATH", "NUGET_PLUGINS_CACHE_PATH"):
            folder = self.out / key.lower()
            folder.mkdir()
            self.env[key] = str(folder)
        self.inputs[Path(__file__).resolve().relative_to(ROOT).as_posix()] = digest(Path(__file__))
        self.record("tools", dotnet=str(args.dotnet), sdk=str(self.sdk), ndk=str(self.ndk), java=str(self.java),
                    feed=str(args.feed), packages={p.name: digest(p) for p in args.feed.glob("*.nupkg")})

    def client(self, issuer):
        public_key = base64.b64decode(issuer.stdout.readline().strip(), validate=True)
        platform, self.runtime = issuer.stdout.readline().strip().split()
        require((platform, self.runtime) == ("win-x64", "10.0.16"), "use the matching .NET 10.0.405 SDK")
        self.target = "android-arm64"
        binding = self.project("Binding", "IRule.cs")
        for file in ("generate.py", "Nova.Language.cs", "abi.json"):
            self.stage(SDK / file, self.build / "sdk" / file)
        self.stage(SDK / "Nova.Game.cs", binding / "Nova.Game.cs")
        app, host = self.build / "Android", self.build / "Host"
        for name in ("MainActivity.cs", "NovaAndroid.csproj", "AndroidManifest.xml"):
            self.stage(APP / name, app / name)
        for name in ("Host.csproj", "Entry.cs"):
            self.stage(APP / name, host / name)
        for file in ("Host/VerifiedPackage.cs", "Recovery/ActivationStore.cs", "Recovery/GameSession.cs"):
            self.stage(SOURCE / file, host / Path(file).name)
        (host / "publisher.spki").write_bytes(public_key)
        identity = hashlib.sha256(json.dumps(self.inputs, sort_keys=True).encode()).hexdigest()
        self.invoke(sys.executable, "-I", "-B", self.build / "sdk/generate.py", "--no-halo",
                    "--platform", "android", "--build-id", identity, "--out", binding)
        shutil.copytree(self.compile(host), self.install)
        (self.install / "scores.json").write_text(json.dumps(POINTS), encoding="utf-8")
        self.issue(issuer, "A", self.install / "baseline")
        for name in FIXED:
            asset = app / "payload" / (name + ".bin")
            asset.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(self.install / name, asset)
        self.frozen = snapshot(self.install)
        command = ["dotnet", "build", app / "NovaAndroid.csproj", "-c", "Release", "-t:SignAndroidPackage",
                   "--disable-build-servers", "-m:1", "-p:AcceptAndroidSdkLicenses=false",
                   "-p:TreatWarningsAsErrors=false", f"-p:ApplicationId={self.package}",
                   f"-p:AndroidSdkDirectory={self.sdk}", f"-p:AndroidNdkDirectory={self.ndk}",
                   f"-p:JavaSdkDirectory={self.java}", f"-p:_ApkDebugKeyStore={self.out / 'debug.keystore'}"]
        print(subprocess.list2cmdline(command), file=self.log, flush=True)
        subprocess.run(command, cwd=self.build, env=self.env, stdout=self.log, stderr=self.errors,
                       timeout=1200, check=True)
        apk, = (app / "bin").rglob("*-Signed.apk")
        self.apk = self.out / "client.apk"
        shutil.copyfile(apk, self.apk)
        self.apk_hash = digest(self.apk)
        self.audit = android_tools(self.apk, self.package, self.sdk, self.java, self.env)
        self.audit["coreclr"] = inspect_apk(self.apk, self.install)
        roots = ET.parse(app / "NovaAndroid.csproj").findall(".//TrimmerRootAssembly[@RootMode='All']")
        require({name for root in roots for name in root.attrib["Include"].split(";")} == BCL_ROOTS,
                "trimmer roots changed")
        linked = app / "obj/Release/net10.0-android/android-arm64/linked"
        assemblies = {path.name for path in linked.glob("*.dll") if path.stat().st_size > 0}
        require_roots(assemblies)
        with zipfile.ZipFile(self.apk) as archive:
            packed = managed_assemblies(archive.read("lib/arm64-v8a/libassemblies.arm64-v8a.blob.so"))
        require(assemblies <= packed, "linked assemblies missing from APK")
        self.audit["managed"] = dict(roots=sorted(BCL_ROOTS), linked=sorted(assemblies), packed=sorted(packed))
        require(not (self.build / "B").exists(), "B built before sealing")
        self.record("sealed", apk=self.apk_hash, fixed=self.frozen, sdkBuildId=identity,
                    audit=self.audit, inputs=self.inputs.copy())

    def candidates(self, issuer):
        # B is a pre-existing source fixture. No B inputs enter the build until after APK signing.
        self.offers = self.out / "offers"
        fields = self.issue(issuer, "B", self.offers / "B")
        retry = self.offers / "B2"
        shutil.copytree(self.offers / "B", retry)
        seal(issuer, retry, fields | {"version": "B2"})
        # Signed, compatible assembly without the declared entry, like an over-trimmed build.
        missing = self.offers / "Missing"
        shutil.copytree(retry, missing)
        self.project("Eligibility", "Score.cs", parent="Missing")
        project = self.project("Rule", "B.cs", parent="Missing")
        source = project / "B.cs"
        text = source.read_text(encoding="utf-8")
        require(text.count("class Reward ") == 1, "entry fixture changed")
        source.write_text(text.replace("class Reward ", "class Removed "), encoding="utf-8")
        compiled = self.compile(project, "-p:Installed=" + str(self.install))
        shutil.copyfile(compiled / "Rule.dll", missing / "Rule.dll")
        require(digest(missing / "Rule.dll") != fields["module"], "expected entry loss")
        seal(issuer, missing, fields | {"version": "Missing", "module": digest(missing / "Rule.dll")})
        self.record("offers", digests=snapshot(self.offers))

    def desktop_contract(self, issuer):
        # Only the manifests change. This companion fixture lets a Windows test
        # exercise the exact host and rule bytes without claiming Android execution.
        self.desktop = self.out / "desktop"
        shutil.copytree(self.install, self.desktop / "fixed")
        for version in ("A", "Missing", "B", "B2"):
            if version == "A":
                module = self.desktop / "fixed/baseline"
            else:
                module = self.desktop / version
                shutil.copytree(self.offers / version, module)
            manifest = json.loads((module / "manifest.json").read_bytes())
            seal(issuer, module, manifest | {"target": "win-x64"})


def build(args):
    out = args.out.resolve()
    require(os.name == "nt" and not out.is_relative_to(ROOT.resolve()), "use a fresh external Windows path")
    require(args.dotnet.is_file() and args.dotnet.name == "dotnet.exe", "missing Android SDK dotnet.exe")
    require(args.feed.is_dir(), "offline feed missing")
    args.dotnet = args.dotnet.resolve()
    os.environ["PATH"] = os.pathsep.join([str(args.dotnet.parent), str(args.java / "bin"), os.environ["PATH"]])
    out.mkdir(parents=True, exist_ok=False)
    with (out / "build.log").open("w", encoding="utf-8") as log, (out / "stderr.log").open("w") as errors:
        run = AndroidBuild(out, log, errors)
        run.configure(args)
        publisher = run.prepare()
        with pipe([publisher], out, run.env, errors, 1800) as issuer:
            run.client(issuer)
            run.candidates(issuer)
            run.desktop_contract(issuer)
        require(digest(run.apk) == run.apk_hash and snapshot(run.install) == run.frozen, "client changed")
        for source, expected in run.inputs.items():
            require(digest(ROOT / source) == expected, f"{source} changed during build")
        result = dict(task="RFPORT-02-PREP", status="PASSED_OFFLINE_ONLY", deviceExecution="not_run",
                      package=run.package, apk=run.apk_hash, bytes=run.apk.stat().st_size,
                      fixed=run.frozen, offers=snapshot(run.offers), audit=run.audit, inputs=run.inputs,
                      desktop=snapshot(run.desktop),
                      runtime=run.runtime, target=run.target, trim="partial", events=digest(out / "events.jsonl"))
        (out / "build.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
        print(f"RFPORT-02 offline only. {out} build.json SHA-256 {digest(out / 'build.json')}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("out", "dotnet", "sdk", "ndk", "java", "feed"):
        parser.add_argument("--" + key, type=Path, required=True)
    build(parser.parse_args())
