"""LBPORT-04. Build an isolated arm64 Android debug APK, then verify on a reserved device."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import shutil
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
    print(f"Built {apk}. Device evidence still required.")


def verify(args, out, log):
    nonce = secrets.token_hex(12)
    manifest = json.loads((out / "build.json").read_text(encoding="utf-8"))
    apk = (out / manifest["apk"]).resolve()
    package = manifest["package"]
    if not re.fullmatch(r"org\.novaengine\.lbport04\.run[0-9a-f]{12}", package):
        raise RuntimeError("Unexpected probe identity")
    if not apk.is_relative_to(out) or digest(apk) != manifest["sha256"]:
        raise RuntimeError("APK changed after build")
    print(manifest, file=log)

    def adb(*command):
        return run(log, args.adb, "-P", args.port, "-s", args.serial, *command)

    def events(marker, count, previous):
        deadline = time.monotonic() + 100
        while time.monotonic() < deadline:
            lines = adb("logcat", "-d", "-v", "raw", "-s", "NovaLB04:I")
            messages = [line.split(" ", 2)[1:] for line in lines.splitlines()
                        if line.startswith(f"{package}/{nonce} ")]
            if any(msg.startswith("FAIL") for _, msg in messages):
                raise RuntimeError("Android probe reported a failure")
            if len(messages) > count or messages[:len(previous)] != previous:
                raise RuntimeError(f"Unexpected activity progress before {marker}")
            if any(msg.startswith(marker) for _, msg in messages):
                if len(messages) != count or not messages[-1][1].startswith(marker):
                    raise RuntimeError(f"Unexpected {marker} ordering")
                return messages
            time.sleep(1)
        raise RuntimeError(f"Timed out waiting for {marker}")

    adb("version")
    for key in ("ro.product.model", "ro.build.version.sdk", "ro.build.fingerprint"):
        adb("shell", "getprop", key)
    if (adb("shell", "getprop", "ro.product.cpu.abi").strip() != "arm64-v8a"
            or adb("shell", "getprop", "ro.kernel.qemu").strip() == "1"
            or args.serial.startswith("emulator-")):
        raise RuntimeError("Need a reserved physical ARM64 device")
    if package in adb("shell", "pm", "list", "packages", package):
        raise RuntimeError("Probe already exists. Build another isolated APK.")
    if "Success" not in adb("install", "-t", apk):
        raise RuntimeError("Install rejected")
    try:
        component = package + "/org.novaengine.lbport04.MainActivity"
        adb("shell", "am", "start", "-W", "-n", component, "--es", "run", nonce)
        startup = events("ready ", 2, [])
        pid = startup[0][0]
        if not pid.isdecimal() or pid != adb("shell", "pidof", package).strip():
            raise RuntimeError("Unexpected application process")
        adb("shell", "input", "keyevent", "KEYCODE_HOME")
        paused = events("paused ", 3, startup)
        adb("shell", "am", "start", "-W", "-n", component)
        observed = events("destroyed", 6, paused)
        if any(process != pid for process, _ in observed):
            raise RuntimeError("Process changed during pause")
        timeline = "\n".join(msg for _, msg in observed)
        expected = (r"create \.NET 10\S* Arm64\nready V04 token=([1-9]\d*/[1-9]\d*)\npaused token=\1\n"
                    r"resumed V04 token=([1-9]\d*/[1-9]\d*) stale=0 callbacks=1\npaused token=\2\ndestroyed")
        match = re.fullmatch(expected, timeline)
        if not match or match[1] == match[2]:
            raise RuntimeError(f"Unexpected activity lifetime\n{timeline}")
    finally:
        if "Success" not in adb("uninstall", package):
            raise RuntimeError(f"Could not remove temporary probe {package}")
    print("LBPORT-04 PASS", file=log)
    print(timeline)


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
    device.add_argument("--serial", required=True)
    args = parser.parse_args()
    out = args.run.resolve()
    if out.is_relative_to(ROOT):
        parser.error("Use a directory outside the source tree")
    if args.task == "build":
        out.mkdir(parents=True, exist_ok=False)
        with (out / "build.log").open("x", encoding="utf-8") as log:
            build(args, out, log)
    else:
        with (out / f"device-{time.time_ns()}.log").open("x", encoding="utf-8") as log:
            verify(args, out, log)


if __name__ == "__main__":
    main()
