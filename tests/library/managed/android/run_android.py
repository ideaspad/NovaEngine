"""LBPORT-04. Build an arm64 Debug APK, verify on a reserved phone or replay saved records.

See DEVICE_REPLAY.md for the independent build and transcript pins.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import stat
import subprocess
import time
import zipfile


ROOT = Path(__file__).resolve().parents[4]
PROBE = ROOT / "probes/library_managed"
CONTRACT = ROOT / "tests/library/embed/contract"


def run(log, *args, timeout=120):
    command = [str(a) for a in args]
    print(subprocess.list2cmdline(command), file=log, flush=True)
    proc = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          timeout=timeout, encoding="utf-8", errors="replace")
    print(proc.stdout, file=log, flush=True)
    proc.check_returncode()
    return proc.stdout


def digest(file):
    with file.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def build(args, out, log):
    sdk, ndk, java, dotnet = [path.resolve() for path in (args.sdk, args.ndk, args.java, args.dotnet)]
    env = {
        "ANDROID_HOME": sdk, "ANDROID_SDK_ROOT": sdk, "ANDROID_USER_HOME": out / "android-home",
        "DOTNET_ROOT": dotnet.parent, "DOTNET_CLI_HOME": out / "home",
        "DOTNET_CLI_TELEMETRY_OPTOUT": "1", "DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE": "true",
        "DOTNET_GENERATE_ASPNET_CERTIFICATE": "false", "JAVA_HOME": java,
        "NUGET_PACKAGES": os.environ.get("NUGET_PACKAGES", out / "packages"), "NUGET_HTTP_CACHE_PATH": out / "nuget",
        "JAVA_TOOL_OPTIONS": f'-Duser.home="{out / "home"}"',
        "TEMP": out / "temp", "TMP": out / "temp",
    }
    for k in ("ANDROID_USER_HOME", "DOTNET_CLI_HOME", "TEMP"):
        env[k].mkdir()
    os.environ.update({k: str(v) for k, v in env.items()})
    os.environ["PATH"] = os.pathsep.join([str(dotnet.parent), str(java / "bin"), os.environ["PATH"]])

    # Use the chosen real provider and the same V04 tables as the other three hosts.
    library = args.provider.resolve() / "engine/library"
    runtime = library / "src/runtime.cpp"
    shared = PROBE / "shared"
    project = PROBE / "android"
    files = [runtime, *sorted((library / "public/nova").glob("*.hpp")), *sorted(runtime.parent.glob("*.hpp")),
             shared / "Transport.cs", shared / "nova_transport.cpp", CONTRACT / "v04.cpp",
             CONTRACT / "v04.h", CONTRACT / "vectors.h", project / "NovaAndroid.csproj",
             project / "MainActivity.cs", Path(__file__)]
    for file in files:
        print(f"{file} sha256={digest(file)}", file=log)
    tools = ndk / "toolchains/llvm/prebuilt/windows-x86_64/bin"
    native = out / "arm64-v8a/libnova_transport.so"
    native.parent.mkdir()
    run(log, dotnet, "--version")
    run(log, java / "bin/javac.exe", "-version")
    run(log, tools / "clang++.exe", "--version")
    run(log, tools / "clang++.exe", "--target=aarch64-linux-android29", "-std=c++20", "-O2",
        "-Wall", "-Wextra", "-Werror", "-fvisibility=hidden", "-fPIC", "-fno-exceptions",
        "-fno-rtti", "-static-libstdc++", "-shared", "-Wl,--no-undefined,--exclude-libs,ALL,-soname,libnova_transport.so",
        "-I", library / "public", "-I", CONTRACT, runtime, CONTRACT / "v04.cpp",
        shared / "nova_transport.cpp", "-o", native, timeout=300)
    elf = run(log, tools / "llvm-readobj.exe", "--file-headers", "--needed-libs", "--dyn-symbols", native)
    if "EM_AARCH64" not in elf or "libc++" in elf or "NovaProbeDispatch" not in elf:
        raise RuntimeError("Unexpected probe ABI or runtime dependency")

    # Copy only the selected sources. Leave the shared project and Android SDK read-only.
    app = out / "android"
    app.mkdir()
    (out / "shared").mkdir()
    for name in ("MainActivity.cs", "NovaAndroid.csproj"):
        shutil.copy2(project / name, app / name)
    shutil.copy2(shared / "Transport.cs", out / "shared/Transport.cs")
    package = "org.novaengine.lbport04.run" + secrets.token_hex(6)
    run(log, dotnet, "build", app / "NovaAndroid.csproj", "-c", "Debug", "-t:SignAndroidPackage",
        "--disable-build-servers", "-p:AcceptAndroidSdkLicenses=false",
        f"-p:ApplicationId={package}", f"-p:NovaProbeLibrary={native}",
        f"-p:AndroidSdkDirectory={sdk}", f"-p:JavaSdkDirectory={java}",
        f"-p:_ApkDebugKeyStore={out / 'debug.keystore'}", timeout=1200)
    apk, = (app / "bin").rglob("*-Signed.apk")
    with zipfile.ZipFile(apk) as archive:
        libs = sorted(name for name in archive.namelist() if name.startswith("lib/"))
        print("\n".join(libs), file=log)
        if not {"lib/arm64-v8a/libnova_transport.so", "lib/arm64-v8a/libcoreclr.so"} <= set(libs):
            raise RuntimeError("Expected ARM64 CoreCLR and the probe in this APK")
    manifest = {"package": package, "apk": apk.relative_to(out).as_posix(),
                "bytes": apk.stat().st_size, "sha256": digest(apk), "native": digest(native)}
    print(manifest, file=log)
    (out / "build.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(f"build.json sha256={digest(out / 'build.json')}")
    print(f"Built {apk}. Device evidence still required.")


def plain_file(path):
    for item in [path, *path.parents]:
        info = item.lstat()
        if (stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0)
                & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)):
            raise RuntimeError(f"Linked probe input: {item}")
    if not path.is_file():
        raise RuntimeError(f"Expected regular probe file: {path}")


def pinned_json(path, pin):
    def unique(pairs):
        data = dict(pairs)
        if len(data) != len(pairs):
            raise RuntimeError("Duplicate probe JSON key")
        return data

    plain_file(path)
    raw = path.read_bytes()
    if hashlib.sha256(raw).hexdigest() != pin:
        raise RuntimeError(f"Wrong independent pin for {path.name}")
    doc = json.loads(raw.decode("utf-8"), object_pairs_hook=unique)
    if not isinstance(doc, dict):
        raise RuntimeError("Invalid probe JSON document")
    return doc


def checked_build(out, pin):
    # A second reviewer only needs the pinned build.json and signed APK.
    manifest = pinned_json(out / "build.json", pin)
    package = manifest.get("package")
    if not isinstance(package, str) or not re.fullmatch(r"org\.novaengine\.lbport04\.run[0-9a-f]{12}", package):
        raise RuntimeError("Unexpected probe identity")
    relative = f"android/bin/Debug/net10.0-android/android-arm64/{package}-Signed.apk"
    if set(manifest) != {"apk", "sha256", "bytes", "package", "native"} or manifest["apk"] != relative:
        raise RuntimeError("APK changed after build")
    apk = out / relative
    plain_file(apk)
    if (type(manifest["bytes"]) is not int or apk.stat().st_size != manifest["bytes"]
            or digest(apk) != manifest["sha256"]):
        raise RuntimeError("APK changed after build")
    with zipfile.ZipFile(apk) as archive:
        native = "lib/arm64-v8a/libnova_transport.so"
        if (archive.namelist().count(native) != 1 or archive.namelist().count("lib/arm64-v8a/libcoreclr.so") != 1
                or hashlib.sha256(archive.read(native)).hexdigest() != manifest["native"]):
            raise RuntimeError("Unexpected ARM64 probe or runtime payload")
    return manifest


def check_target(serial, port, pause):
    if (not isinstance(serial, str) or not serial or not serial.isprintable() or any(c.isspace() for c in serial)
            or serial.casefold().startswith("emulator-")):
        raise RuntimeError("Need a reserved physical ARM64 device")
    if not isinstance(port, str) or not re.fullmatch(r"[1-9][0-9]{0,4}", port) or int(port) > 65535:
        raise RuntimeError("Invalid ADB server port")
    if pause not in ("keyevent", "intent"):
        raise RuntimeError("Invalid HOME method")


def check_phone(adb):
    if adb("get-state").strip() != "device":
        raise RuntimeError("Android device not ready or unauthorized")
    keys = ("ro.product.model", "ro.product.manufacturer", "ro.hardware", "ro.build.version.sdk",
            "ro.build.version.release", "ro.build.fingerprint", "ro.product.cpu.abi")
    props = {key: adb("shell", "getprop", key).strip() for key in keys}
    qemu = [adb("shell", "getprop", key).strip() for key in ("ro.kernel.qemu", "ro.boot.qemu")]
    sdk = props["ro.build.version.sdk"]
    if (not all(value and value.isprintable() for value in props.values())
            or props["ro.product.cpu.abi"] != "arm64-v8a"
            or not re.fullmatch(r"[0-9]+", sdk) or int(sdk) < 29
            or any(value not in ("", "0") for value in qemu)
            or props["ro.hardware"].casefold() in ("ranchu", "goldfish", "cutf_cvm", "qemu")
            or any(token in props["ro.product.model"].casefold() for token in
                   ("emulator", "sdk_gphone", "android sdk built for", "cuttlefish"))):
        raise RuntimeError("Need a reserved physical ARM64 device")


def exercise(adb, manifest, nonce, pause, *, offline):
    """Drive the live probe and validate the same sequence against a read-only transcript."""
    package = manifest["package"]

    def start(*options):
        result = adb("shell", "am", "start", "-W", *options)
        if "Status: ok" not in result.splitlines():
            raise RuntimeError("Android Activity launch was not confirmed")

    def events(marker, count, previous):
        deadline = time.monotonic() + 100
        while time.monotonic() < deadline:
            lines = adb("logcat", "-d", "-v", "raw", "-s", "NovaLB04:I")
            messages = [line.split(" ", 2)[1:] for line in lines.splitlines()
                        if line.startswith(f"{package}/{nonce} ")]
            if any(len(row) != 2 for row in messages):
                raise RuntimeError("Malformed Android probe event")
            if any(msg.startswith("FAIL") for _, msg in messages):
                raise RuntimeError("Android probe reported a failure")
            if len(messages) > count or messages[:len(previous)] != previous:
                raise RuntimeError(f"Unexpected activity progress before {marker}")
            if any(msg.startswith(marker) for _, msg in messages):
                if len(messages) != count or not messages[-1][1].startswith(marker):
                    raise RuntimeError(f"Unexpected {marker} ordering")
                return messages
            if not offline:
                time.sleep(1)
        raise RuntimeError(f"Timed out waiting for {marker}")

    if not adb("version").startswith("Android Debug Bridge version "):
        raise RuntimeError("Missing Android Debug Bridge version")
    check_phone(adb)
    installed = adb("shell", "pm", "list", "packages", package).strip()
    if installed:
        raise RuntimeError("Probe already exists or absence was not confirmed. Build another isolated APK.")
    if adb("install", "-t", manifest["apk"]).strip().splitlines()[-1:] != ["Success"]:
        raise RuntimeError("Install rejected")
    try:
        component = package + "/org.novaengine.lbport04.MainActivity"
        start("-n", component, "--es", "run", nonce)
        startup = events("ready ", 2, [])
        pid = startup[0][0]
        if not re.fullmatch(r"[1-9][0-9]*", pid) or pid != adb("shell", "pidof", package).strip():
            raise RuntimeError("Unexpected application process")
        if pause == "intent":
            start("-a", "android.intent.action.MAIN", "-c", "android.intent.category.HOME")
        else:
            adb("shell", "input", "keyevent", "KEYCODE_HOME")
        paused = events("paused ", 3, startup)
        start("-n", component)
        observed = events("destroyed", 6, paused)
        if any(process != pid for process, _ in observed):
            raise RuntimeError("Process changed during pause")
        timeline = "\n".join(msg for _, msg in observed)
        expected = (r"create \.NET 10\.0\.[0-9]+ Arm64\nready V04 token=([1-9][0-9]*/[1-9][0-9]*)\npaused token=\1\n"
                    r"resumed V04 token=([1-9][0-9]*/[1-9][0-9]*) stale=0 callbacks=1\npaused token=\2\ndestroyed")
        match = re.fullmatch(expected, timeline)
        if not match or match[1] == match[2] or any(
                int(v) > 0xffffffff for token in match.groups() for v in token.split("/")):
            raise RuntimeError(f"Unexpected activity lifetime\n{timeline}")
    finally:
        if adb("uninstall", package).strip().splitlines()[-1:] != ["Success"]:
            raise RuntimeError(f"Could not remove temporary probe {package}")
    return timeline


SCHEMA = "nova.library.managed.android.probe.v1"


def verify(args, out, log):
    manifest = checked_build(out, args.pin)
    check_target(args.serial, args.port, args.pause)
    print(manifest, file=log)
    nonce = secrets.token_hex(12)
    records = []

    def adb(*command):
        actual = list(command)
        if actual[0] == "install":
            actual[-1] = out / manifest["apk"]
        response = run(log, args.adb, "-P", args.port, "-s", args.serial, *actual)
        records.append({"args": list(command), "stdout": response})
        return response

    timeline = exercise(adb, manifest, nonce, args.pause, offline=False)
    checked_build(out, args.pin)
    print("LBPORT-04 PASS", file=log)
    print(timeline)
    return dict(schema=SCHEMA, buildPin=args.pin, serial=args.serial, port=args.port,
                pause=args.pause, nonce=nonce, records=records)


def replay(out, build_pin, serial, trace, trace_pin):
    manifest = checked_build(out, build_pin)
    doc = pinned_json(trace, trace_pin)
    if (set(doc) != {"schema", "buildPin", "serial", "port", "pause", "nonce", "records"}
            or doc["schema"] != SCHEMA or doc["serial"] != serial or doc["buildPin"] != build_pin
            or not isinstance(doc["nonce"], str) or not re.fullmatch("[0-9a-f]{24}", doc["nonce"])
            or not isinstance(doc["records"], list)):
        raise RuntimeError("Wrong probe capture, serial or build")
    check_target(serial, doc["port"], doc["pause"])
    records = iter(doc["records"])

    def recorded(*command):
        row = next(records, None)
        if (not isinstance(row, dict) or set(row) != {"args", "stdout"}
                or row["args"] != list(command) or not isinstance(row["stdout"], str)):
            raise RuntimeError(f"Missing or mismatched recorded command: {command[0]}")
        return row["stdout"]

    timeline = exercise(recorded, manifest, doc["nonce"], doc["pause"], offline=True)
    if any(True for _ in records):
        raise RuntimeError("Unexpected commands after probe cleanup")
    return dict(status="MATCHED_OFFLINE_ONLY", deviceExecution="not_run", buildPin=build_pin,
                apkSha256=manifest["sha256"], tracePin=trace_pin, serial=serial, timeline=timeline.splitlines())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run", type=Path, required=True, help="External directory, new for each build")
    tasks = parser.add_subparsers(required=True, dest="task")
    compile_app = tasks.add_parser("build", help="Windows host with .NET 10 Android workload")
    for name in ("sdk", "ndk", "java", "dotnet"):
        compile_app.add_argument("--" + name, type=Path, required=True)
    compile_app.add_argument("--provider", type=Path, default=ROOT, help="Tree with LBBASE-01 sources")
    device = tasks.add_parser("device", help="Use only after reserving and checking the physical device")
    device.add_argument("--adb", type=Path, required=True)
    device.add_argument("--port", default="5037")
    device.add_argument("--pause", choices=("keyevent", "intent"), default="keyevent")
    saved = tasks.add_parser("replay", help="Read-only verification of one independently pinned command trace")
    saved.add_argument("--trace", type=Path, required=True)
    saved.add_argument("--trace-pin", required=True)
    for task in (device, saved):
        task.add_argument("--serial", required=True)
        task.add_argument("--pin", required=True, help="Independent SHA-256 of build.json")
    args = parser.parse_args()
    out = args.run.absolute()
    if out.resolve().is_relative_to(ROOT):
        parser.error("Use a directory outside the source tree")
    if args.task == "build":
        out.mkdir(parents=True, exist_ok=False)
        with (out / "build.log").open("x", encoding="utf-8") as log:
            build(args, out, log)
        return
    try:
        if args.task == "replay":
            print(json.dumps(replay(out, args.pin, args.serial, args.trace, args.trace_pin), sort_keys=True))
            return
        path = out / f"device-{time.time_ns()}.json"
        with path.with_suffix(".log").open("x", encoding="utf-8") as log:
            capture = verify(args, out, log)
        with path.open("x", encoding="utf-8") as trace:
            json.dump(capture, trace, indent=2)
        print(f"Trace {path} sha256={digest(path)}")
    except (OSError, ValueError, RuntimeError, zipfile.BadZipFile, subprocess.SubprocessError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
