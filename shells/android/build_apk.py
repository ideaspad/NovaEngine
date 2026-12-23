"""Offline API 29+ APK. No Gradle, package downloads or persistent signing identity."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import subprocess
import zipfile


def configured_path(default, *keys):
    for key in keys:
        value = os.environ.get(key, "").strip()
        if value:
            return Path(value).resolve()
    return Path(default)


SOURCE = Path(__file__).resolve().parent
ROOT = SOURCE.parents[1]
ASSET_TAG = b"NOVA-ANDROID-PROBE/1"
JAVA = SOURCE / "java/com/novaengine/android/NovaActivity.java"
JAVA_PACKAGE = "com.novaengine.android"
ACTIVITY = JAVA_PACKAGE + ".NovaActivity"
HOST = configured_path("C:/AA/.temp/NovaEngine/TASK-008-03/toolchain", "NOVA_TOOLCHAIN_ROOT")
SDK = configured_path("D:/Android/Sdk", "ANDROID_HOME", "ANDROID_SDK_ROOT")
NDK = configured_path(SDK / "ndk/28.2.13676358", "ANDROID_NDK_HOME", "ANDROID_NDK_ROOT", "ANDROID_NDK")
LLVM = NDK / "toolchains/llvm/prebuilt/windows-x86_64/bin"
TOOLS = SDK / "build-tools/35.0.0"
JAR = SDK / "platforms/android-35/android.jar"
JDK = configured_path("C:/Program Files/Java/jdk-17", "JAVA_HOME")
ABIS = {"arm64-v8a": ("ELF64", "AArch64"), "armeabi-v7a": ("ELF32", "ARM")}
LIB = "libnova_android_shell.so"
D8 = [JDK / "bin/java.exe", "-cp", TOOLS / "lib/d8.jar", "com.android.tools.r8.D8"]
SIGNER = [JDK / "bin/java.exe", "-jar", TOOLS / "lib/apksigner.jar"]
AAPT = TOOLS / "aapt2.exe"
ALIGN = TOOLS / "zipalign.exe"


def digest(file):
    return {"bytes": file.stat().st_size, "sha256": hashlib.sha256(file.read_bytes()).hexdigest()}


def isolated_application_id(value=None):
    """Only a fresh probe namespace can be used for device verification."""
    if value is None:
        value = "com.novaengine.probe.r" + secrets.token_hex(8)
    if not isinstance(value, str) or not re.fullmatch(r"com\.novaengine\.probe\.[a-z][a-z0-9_]{0,47}", value):
        raise ValueError("Expected a dedicated com.novaengine.probe.<name> application ID")
    return value


class Build:
    def __init__(self, output, *, application_id=JAVA_PACKAGE):
        self.application_id = JAVA_PACKAGE if application_id == JAVA_PACKAGE else isolated_application_id(application_id)
        self.out = output.resolve()
        if self.out.is_relative_to(ROOT) or ROOT.is_relative_to(self.out):
            raise ValueError("Select a fresh directory outside the source tree")
        self.out.mkdir(parents=True, exist_ok=True)
        if any(self.out.iterdir()):
            raise FileExistsError(f"Refusing to mix results in {self.out}. Select a fresh --output.")
        self.apk = self.out / "NovaEngineAndroid.apk"
        (self.out / "logs").mkdir()
        temp = self.out / "temp"
        temp.mkdir()
        paths = [p for p in os.get_exec_path() if p]
        self.env = dict(os.environ, PATH=os.pathsep.join(map(str, [HOST / "w64devkit/bin", HOST,
                                                                  JDK / "bin", *paths])),
                        TEMP=str(temp), TMP=str(temp), TMPDIR=str(temp), JAVA_HOME=str(JDK),
                        ANDROID_HOME=str(SDK), ANDROID_SDK_ROOT=str(SDK), ANDROID_NDK_HOME=str(NDK),
                        PYTHONDONTWRITEBYTECODE="1")
        self.cmake = shutil.which("cmake.exe", path=self.env["PATH"])
        if not self.cmake:
            raise RuntimeError("cmake.exe missing")

    def run(self, label, *args, extra_env=None):
        argv = list(map(str, args))
        log = self.out / "logs" / (label + ".txt")
        print(label, flush=True)
        with log.open("xb") as stream:
            result = subprocess.run(argv, cwd=self.out, env=self.env | (extra_env or {}),
                                    shell=False, stdout=stream, stderr=subprocess.STDOUT)
        with (self.out / "commands.jsonl").open("a", encoding="utf-8") as journal:
            print(json.dumps(dict(step=label, argv=argv, exit=result.returncode)), file=journal)
        text = log.read_bytes().decode("utf-8", "replace")
        if result.returncode:
            raise RuntimeError(f"{log} exit {result.returncode}\n{text[-2000:]}")
        return text

    def compile(self, name, source, flags, *targets):
        folder = self.out / name
        self.run(name + "-configure", self.cmake, "-G", "Ninja", "-S", source, "-B", folder,
                 f"-DCMAKE_MAKE_PROGRAM={(HOST / 'ninja.exe').as_posix()}", "-DCMAKE_BUILD_TYPE=Release",
                 "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", *flags)
        self.run(name + "-build", self.cmake, "--build", folder, "--parallel", "2", "--target", *targets)
        return folder

    def build(self):
        for abi in ABIS:
            folder = self.compile(abi, SOURCE, [
                f"-DCMAKE_TOOLCHAIN_FILE={(NDK / 'build/cmake/android.toolchain.cmake').as_posix()}",
                f"-DANDROID_ABI={abi}", "-DANDROID_PLATFORM=android-29", "-DANDROID_STL=c++_static"
            ], "nova_android_shell")
            stage = self.out / "lib" / abi
            stage.mkdir(parents=True)
            self.run("strip-" + abi, LLVM / "llvm-strip.exe", "--strip-unneeded",
                     "-o", stage / LIB, folder / LIB)
        self.package()

    def package(self):
        classes = self.out / "classes"
        classes.mkdir()
        assets = self.out / "assets"
        assets.mkdir()
        (assets / "probe.txt").write_bytes(ASSET_TAG)
        self.run("resources", AAPT, "compile", "--dir", SOURCE / "res", "-o", "resources.zip")
        rename = [] if self.application_id == JAVA_PACKAGE else ["--rename-manifest-package", self.application_id]
        self.run("link", AAPT, "link", "-I", JAR, "--manifest", SOURCE / "AndroidManifest.xml", *rename,
                 "-A", "assets", "-o", "base.apk", "resources.zip")
        self.run("javac", JDK / "bin/javac.exe", "-encoding", "UTF-8", "-source", "8", "-target", "8",
                 "-bootclasspath", JAR, "-classpath", TOOLS / "core-lambda-stubs.jar", "-d", classes, JAVA)
        self.run("dex", *D8, "--release", "--min-api", "29", "--lib", JAR,
                 "--output", self.out, *sorted(classes.rglob("*.class")))
        with zipfile.ZipFile(self.out / "base.apk", "a", compression=zipfile.ZIP_STORED) as apk:
            for path in ["classes.dex", *(f"lib/{abi}/{LIB}" for abi in ABIS)]:
                apk.write(self.out / path, path)
        self.run("align", ALIGN, "-P", "16", "4", "base.apk", "aligned.apk")
        key = "debug.p12"
        password = {"NOVA_DEBUG_PASSWORD": secrets.token_hex(24)}
        self.run("keygen", JDK / "bin/keytool.exe", "-genkeypair", "-alias", "nova", "-keystore", key,
                 "-storetype", "PKCS12", "-keyalg", "RSA", "-keysize", "2048", "-validity", "3650",
                 "-dname", "CN=Nova Local Debug", "-storepass:env", "NOVA_DEBUG_PASSWORD",
                 "-noprompt", extra_env=password)
        self.run("sign", *SIGNER, "sign", "--ks", key, "--ks-key-alias", "nova",
                 "--ks-pass", "env:NOVA_DEBUG_PASSWORD", "--v4-signing-enabled", "false",
                 "--out", self.apk, "aligned.apk", extra_env=password)
        self.run("alignment", ALIGN, "-c", "-P", "16", "-v", "4", self.apk)
        self.run("signature", *SIGNER, "verify", "--verbose", "--print-certs", self.apk)
        print(self.apk, digest(self.apk), flush=True)


def options():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True, help="Fresh directory outside the source tree")
    parser.add_argument("--application-id", default=JAVA_PACKAGE, help="Optional isolated com.novaengine.probe.<name>")
    args = parser.parse_args()
    return Build(args.output, application_id=args.application_id)


if __name__ == "__main__":
    options().build()
