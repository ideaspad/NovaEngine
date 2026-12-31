"""Build the one-use RFPORT-04 System WebView APK. No device commands in this CLI."""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import secrets
import socket
import subprocess
import sys
import time
import zipfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
SOURCE = ROOT / "probes/refactor/targets/web/android"
BASE = Path("C:/NovaRefPort02")
SDK = BASE / "tools/sdk"
TOOLS = SDK / "build-tools/36.0.0"
JDK = BASE / "jdk"
PLATFORM = SDK / "platforms/android-36/android.jar"
ADB = Path("E:/NovaRecheck30/HostTools/sdk/platform-tools/adb.EXE")
PORT = 48628
SITE = "63bbda474e19fb2228548aa9318af2b87ad3a6edfbcefc7b6582d9eaf686e326"
PAGE = f"http://127.0.0.1:{PORT}/index.html#"
PREFIX = "org.novaengine.rfport04.s"
ACTIVITY = "org.novaengine.rfport04.MainActivity"
HOME = "com.miui.home/.launcher.Launcher"
HOME_ARGS = "-a android.intent.action.MAIN -c android.intent.category.HOME"
HOME_START = "am start -W --user 0 " + HOME_ARGS + " -n " + HOME
HEX = r"[0-9a-f]{64}"
APK = "client.apk"
FILES = (APK, "signature.txt", "badging.txt", "xmltree.txt", "AndroidManifest.xml", "MainActivity.java", "build.log")


def require(condition, label):
    if not condition:
        raise ValueError(label)


def canonical(obj):
    return json.dumps(obj, sort_keys=True, ensure_ascii=True, allow_nan=False, separators=(",", ":")).encode()


def read_json(data):
    def unique(pairs):
        obj = dict(pairs)
        require(len(obj) == len(pairs), "duplicate key")
        return obj

    return json.loads(data, object_pairs_hook=unique)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def fresh(path):
    path = path.resolve()
    require(not path.is_relative_to(ROOT), "external output required")
    path.mkdir(parents=True, exist_ok=False)
    return path


def inputs():
    return {f.relative_to(ROOT).as_posix(): digest(f) for f in
            (SOURCE / "AndroidManifest.xml", SOURCE / "MainActivity.java", Path(__file__).resolve())}


def manifest(package):
    template = (SOURCE / "AndroidManifest.xml").read_bytes()
    placeholder = b"org.novaengine.rfport04.shell"
    require(template.count(placeholder) == 1, "manifest template")
    return template.replace(placeholder, package.encode())


def check_apk(out, package):
    require(re.fullmatch(re.escape(PREFIX) + r"[0-9a-f]{32}", package), "package format")
    require((out / "AndroidManifest.xml").read_bytes() == manifest(package) and
            (out / "MainActivity.java").read_bytes() == (SOURCE / "MainActivity.java").read_bytes(),
            "unexpected build sources")
    with zipfile.ZipFile(out / APK) as archive:
        files = archive.namelist()
        require(len(files) == len(set(files)) and {"AndroidManifest.xml", "classes.dex"} <= set(files)
                and set(files) <= {"AndroidManifest.xml", "classes.dex", "resources.arsc"}, "APK contents")
    badging = (out / "badging.txt").read_text(encoding="utf-8")
    require(re.findall(r"^package: name='([^']+)'", badging, re.M) == [package] and
            re.findall(r"^uses-permission\S*: name='([^']+)'", badging, re.M) == ["android.permission.INTERNET"]
            and "application-debuggable" not in badging and "launchable-activity" not in badging
            and "targetSdkVersion:'36'" in badging and "minSdkVersion:'29'" in badging
            and "testOnly='-1'" in badging, "APK manifest")
    tree = (out / "xmltree.txt").read_text(encoding="utf-8")
    require(re.findall(r"^\s+E: (\S+)", tree, re.M) == [
        "manifest", "uses-sdk", "uses-permission", "application", "activity"], "unexpected manifest entry")
    for key, value in {"debuggable": "false", "testOnly": "true", "allowBackup": "false",
                       "excludeFromRecents": "true", "noHistory": "true", "exported": "true",
                       "permission": '"android.permission.DUMP"'}.items():
        require(re.findall(r":" + key + r"\(0x[0-9a-f]+\)=(\S+)", tree) == [value], "APK attribute " + key)
    require(re.findall(r':name\(0x[0-9a-f]+\)="([^"]+)"', tree) ==
            ["android.permission.INTERNET", ACTIVITY], "APK entry point")
    signature = (out / "signature.txt").read_text(encoding="utf-8")
    cert = re.findall(r"^Signer #1 certificate SHA-256 digest: (" + HEX + ")$", signature, re.M)
    require(len(cert) == 1 and "Verified using v3 scheme (APK Signature Scheme v3): true" in signature and
            re.search(r"^Number of signers: 1$", signature, re.M), "APK signature")
    return cert[0]


def verify_build(build_dir, pin):
    require(digest(build_dir / "build.json") == pin, "build pin")
    record = read_json((build_dir / "build.json").read_bytes())
    require(record["site"] == SITE and record["inputs"] == inputs() and
            record["files"] == {name: digest(build_dir / name) for name in FILES} and
            record["signer"] == check_apk(build_dir, record["package"]), "build drift")
    return record


def build(out):
    out = fresh(out)
    package = PREFIX + secrets.token_hex(16)
    source = inputs()
    (out / "AndroidManifest.xml").write_bytes(manifest(package))
    (out / "MainActivity.java").write_bytes((SOURCE / "MainActivity.java").read_bytes())
    for directory in ("classes", "dex", "tmp", "home"):
        (out / directory).mkdir()
    tools = [JDK / "bin" / (name + ".exe") for name in ("java", "javac", "keytool")]
    tools.extend(TOOLS / name for name in ("aapt2.exe", "zipalign.exe", "lib/d8.jar",
                                         "lib/apksigner.jar", "core-lambda-stubs.jar"))
    tool_pins = {p.relative_to(BASE).as_posix(): digest(p) for p in [*tools, PLATFORM]}
    java, javac, keytool, aapt, align, d8, signer, stubs = tools
    home = str(out / "home")
    temp = str(out / "tmp")
    env = {k: os.environ[k] for k in ("SystemRoot", "WINDIR", "SystemDrive", "ComSpec") if k in os.environ}
    env.update(PATH=os.pathsep.join((str(JDK / "bin"), str(TOOLS), str(Path(env["SystemRoot"]) / "System32"))),
               JAVA_HOME=str(JDK), ANDROID_HOME=str(SDK), ANDROID_USER_HOME=home, TEMP=temp, TMP=temp,
               USERPROFILE=home, HOME=home, APPDATA=home, LOCALAPPDATA=home)
    jvm = ["-XX:-UsePerfData", "-Duser.home=" + home, "-Djava.io.tmpdir=" + temp]
    jargs = ["-J" + arg for arg in jvm]

    def run(*args):
        command = list(map(str, args))
        with (out / "build.log").open("ab") as log:
            log.write(canonical(command) + b"\n")
            result = subprocess.run(command, cwd=out, env=env, stdin=subprocess.DEVNULL,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
            log.write(result.stdout)
            require(result.returncode == 0, "build command failed, inspect build.log")
            return result.stdout

    run(aapt, "link", "-I", PLATFORM, "--manifest", "AndroidManifest.xml", "-o", "unsigned.apk")
    run(javac, *jargs, "-source", "8", "-target", "8", "-bootclasspath", os.pathsep.join(map(str, [PLATFORM, stubs])),
        "-encoding", "UTF-8", "-g:none", "-d", "classes", "MainActivity.java")
    run(java, *jvm, "-cp", d8, "com.android.tools.r8.D8", "--min-api", 29, "--lib", PLATFORM,
        "--output", "dex", *sorted((out / "classes").rglob("*.class")))
    with zipfile.ZipFile(out / "unsigned.apk", "a") as archive:
        archive.write(out / "dex/classes.dex", "classes.dex")
    run(align, "4", "unsigned.apk", "aligned.apk")
    key = out / "one-use.p12"
    env["RF_KEY"] = secrets.token_hex(24)
    try:
        run(keytool, *jargs, "-genkeypair", "-keystore", key, "-storetype", "PKCS12", "-storepass:env", "RF_KEY",
            "-keypass:env", "RF_KEY", "-keyalg", "RSA", "-keysize", 2048, "-dname", "CN=RFPORT04",
            "-validity", 2, "-alias", "test")
        run(java, *jvm, "-jar", signer, "sign", "--ks", key, "--ks-pass", "env:RF_KEY",
            "--v1-signing-enabled", "false", "--v4-signing-enabled", "false", "--out", APK, "aligned.apk")
    finally:
        del env["RF_KEY"]
        key.unlink(missing_ok=True)
    run(align, "-c", "4", APK)
    (out / "signature.txt").write_bytes(run(java, *jvm, "-jar", signer, "verify", "--verbose", "--print-certs", APK))
    (out / "badging.txt").write_bytes(run(aapt, "dump", "badging", APK))
    (out / "xmltree.txt").write_bytes(run(aapt, "dump", "xmltree", APK, "--file", "AndroidManifest.xml"))
    record = dict(package=package, site=SITE, inputs=source, tools=tool_pins, signer=check_apk(out, package),
                  files={name: digest(out / name) for name in FILES})
    (out / "build.json").write_bytes(canonical(record))
    pin = digest(out / "build.json")
    verify_build(out, pin)
    return pin


def token_for(url):
    match = re.fullmatch(re.escape(PAGE) + r"([0-9a-f]{32})\." + SITE, url)
    require(match, "unexpected launch URL")
    return match[1]


def authorize(serial, claims):
    require(re.fullmatch("[a-zA-Z0-9]{8,40}", serial), "missing explicit physical device")
    slots = [row for row in claims if row["task"] == "RFPORT-REDMI-SLOT" and row["state"] == "Active"]
    ports = [row for row in claims if row["task"] == "RFPORT-REDMI-PORTS" and row["state"] == "Active"]
    require(len(slots) == len(ports) == 1 and slots[0]["owner"] == ports[0]["owner"] and
            {"device:" + serial.casefold(), "device:redmi-22041216c", "web-devices"} <= set(slots[0]["resources"])
            and {"adb:reverse:48628", "tcp:127.0.0.1:48627"} <= set(ports[0]["resources"]), "inactive device lease")


def connect(serial):
    claims = subprocess.check_output([sys.executable, "-B", "-X", "utf8", "scripts/agent_claims.py", "list"], cwd=ROOT)
    authorize(serial, read_json(claims))
    require(os.name == "nt" and ADB.is_file(), "approved adb unavailable")
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("ADB_", "ANDROID_ADB_"))
           and k.upper() != "ANDROID_SERIAL"}

    def adb(*args):
        try:
            with socket.create_connection(("127.0.0.1", 5037), timeout=2):
                pass
            result = subprocess.run([str(ADB), "-P", "5037", "-s", serial, *args], env=env,
                                    capture_output=True, stdin=subprocess.DEVNULL, timeout=60)
            warning = args == ("shell", HOME_START) and re.fullmatch(
                rb"Warning: Activity not started, (its current task has been brought to the front|"
                rb"intent has been delivered to currently running top-most instance)\.?", result.stderr.strip())
            require(result.returncode == 0 and (not result.stderr.strip() or warning), "ADB command refused")
            return result.stdout.decode().strip()
        except (OSError, subprocess.SubprocessError, UnicodeError):
            raise RuntimeError("ADB transport failure") from None

    return adb


def uid_for(output, package):
    match = re.fullmatch(re.escape("package:" + package) + r" uid:([1-9][0-9]{4})", output)
    require(match, "ambiguous package or UID")
    return int(match[1])


def check_status(activity, package, uid, url_sha):
    require(activity["package"] == package and type(activity["uid"]) is int and activity["uid"] == uid and
            activity["urlSha256"] == url_sha and activity["main"] is True and activity["visible"] is True,
            "foreign or hidden activity")
    provider = activity["provider"]
    require(re.fullmatch(r"[a-zA-Z][\w.]+", provider["package"]) and provider["version"] and
            type(provider["code"]) is int and provider["code"] > 0, "unidentified WebView provider")
    for field in ("pid", "elapsed", "blocked", "interruptions", "opened", "closed"):
        require(type(activity[field]) is int and activity[field] >= 0, "invalid activity counters")
    require(activity["pid"] and activity["elapsed"] and activity["blocked"] == activity["interruptions"] == 0,
            "interrupted or blocked WebView")
    require(activity["opened"] == activity["closed"] == 0 and activity["sawBoth"] is False or
            activity["opened"] == activity["closed"] == 1 and activity["sawBoth"] is True,
            "unexpected popup state")


def reconstruct(out):
    raw = (out / "session.jsonl").read_bytes()
    rows = [read_json(line) for line in raw.splitlines()]
    require([r["step"] for r in rows] == ["prepared", "vacant", "installed", "confirmed", "launched",
                                        "finished", "home", "reconfirmed", "removed", "absent"], "incomplete session")
    stamps = [r["ns"] for r in rows]
    require(stamps == sorted(stamps) and all(type(v) is int and v > 0 for v in stamps), "event clock")
    start = rows[0]
    build_record = verify_build(out / "build", start["buildPin"])
    package = build_record["package"]
    apk_sha = build_record["files"][APK]
    require(start["package"] == package and re.fullmatch(HEX, start["urlSha256"]), "wrong launch record")
    require(rows[1]["device"] == ["22041216C", "xaga", "0"] and rows[1]["home"] == HOME and
            rows[2]["args"] == ["install", "-R", "-t", "--user", "0"] and rows[2]["result"] == "Success" and
            rows[6]["home"] == HOME and rows[8]["result"] == "Success" and rows[9]["remaining"] == "",
            "unexpected installation or cleanup")
    owner = rows[3]["owner"]
    require(owner == rows[7]["owner"] and owner["apk"] == apk_sha and owner["package"] == package and
            re.fullmatch(HEX, owner["pathHash"]) and type(owner["uid"]) is int and 10000 <= owner["uid"] < 100000,
            "installed package changed")
    launch, final = (rows[i]["activity"] for i in (4, 5))
    for item in (launch, final):
        check_status(item, package, owner["uid"], start["urlSha256"])
    require(launch["pid"] == final["pid"] and launch["provider"] == final["provider"] and
            launch["elapsed"] < final["elapsed"] and launch["opened"] == 0 and final["sawBoth"], "popup lifecycle")
    return dict(buildPin=start["buildPin"], package=package, apk=apk_sha, uid=owner["uid"], provider=final["provider"],
                port=PORT, urlSha256=start["urlSha256"], windows=2, cleanup=True, evidence=sha256(raw).hexdigest(),
                moments={r["step"]: r["ns"] for r in rows})


def verify_session(out):
    result = reconstruct(out)
    require((out / "session.json").read_bytes() == canonical(result), "session summary drift")
    return result


class Shell:
    """Called only by the mobile runner inside its reserved reverse mapping."""

    def __init__(self, build_dir, out, adb, serial, pin):
        require(Path(adb) == ADB, "unapproved adb")
        self.build_dir = Path(build_dir)
        self.out = Path(out)
        self.serial = serial
        self.pin = pin
        self.installed = False
        self.owner = None
        self.opened = False
        self.entered = False

    def __enter__(self):
        require(not self.entered and not self.opened, "session reused")
        self.out = fresh(self.out)
        self.local = self.out / "build"
        self.local.mkdir()
        for name in (*FILES, "build.json"):
            (self.local / name).write_bytes((self.build_dir / name).read_bytes())
        record = verify_build(self.local, self.pin)
        self.package = record["package"]
        self.apk_sha = record["files"][APK]
        self.component = self.package + "/" + ACTIVITY
        self.entered = True
        return self

    def record(self, step, **fields):
        self.phase = step
        with (self.out / "session.jsonl").open("ab") as stream:
            stream.write(canonical(dict(step=step, ns=time.monotonic_ns(), **fields)) + b"\n")

    def shell(self, command):
        return self.adb("shell", command)

    def focused(self, component):
        name = "com.miui.home/com.miui.home.launcher.Launcher" if component == HOME else component
        result = self.shell("dumpsys window displays | grep 'mCurrentFocus=' | "
                            f"grep -qF ' u0 {name}}}' && echo yes || echo no")
        require(result in ("yes", "no"), "focus unavailable")
        return result == "yes"

    def vacant(self):
        require(self.shell("pm list packages -u " + self.package) == "", "package or retained data present")

    def preflight(self):
        self.adb = connect(self.serial)
        require(self.adb("get-serialno") == self.serial and self.adb("get-state") == "device", "wrong device")
        identity = [self.shell("getprop ro.product.model"), self.shell("getprop ro.product.device"),
                    self.shell("am get-current-user")]
        require(identity == ["22041216C", "xaga", "0"] and self.shell("getprop ro.kernel.qemu") in ("", "0")
                and self.shell("getprop ro.boot.qemu") in ("", "0"),
                "wrong target")
        require(self.shell("dumpsys power | grep '^  mWakefulness='") == "mWakefulness=Awake" and
                self.shell("dumpsys window policy | grep 'showing='") == "showing=false", "screen unavailable")
        require(self.shell("pm help | grep -E '^[[:space:]]*-R:'") ==
                "-R: disallow replacement of existing application", "non-replacing install unsupported")
        home = self.shell("cmd package resolve-activity --brief --user 0 " + HOME_ARGS)
        require(home and home.splitlines()[-1] == HOME and self.focused(HOME), "HOME not ready")
        self.vacant()
        self.record("vacant", device=identity, home=HOME)

    def identity(self):
        package = self.package
        global_uid = uid_for(self.shell("pm list packages -U " + package), package)
        local_uid = uid_for(self.shell("pm list packages -U --user 0 " + package), package)
        require(global_uid == local_uid, "user mismatch")
        path = self.shell("pm path --user 0 " + package)
        expected = r"package:(/data/app/(?:~~[A-Za-z0-9_+=-]+/)?" + re.escape(package) + r"-[A-Za-z0-9_+=-]+/base\.apk)"
        match = re.fullmatch(expected, path)
        require(match, "unexpected APK location")
        remote = match[1]
        checksum = self.shell("sha256sum " + remote)
        require(checksum.split() == [self.apk_sha, remote], "installed APK mismatch")
        return dict(package=package, uid=global_uid, apk=self.apk_sha, pathHash=sha256(remote.encode()).hexdigest())

    def confirm(self):
        # Do not silently reacquire an installation once identity has drifted.
        owner, self.owner = self.owner, None
        require(owner is not None and self.identity() == owner, "package ownership changed")
        self.owner = owner

    def activity(self, launching=False):
        deadline = time.monotonic() + (20 if launching else 3)
        while time.monotonic() < deadline:
            if self.focused(self.component):
                line = self.shell(f"dumpsys activity {self.component} | grep -F 'NOVA_WEBVIEW_04 ' || :")
                if line:
                    require(line.startswith("NOVA_WEBVIEW_04 "), "invalid activity receipt")
                    result = read_json(line.split(" ", 1)[1])
                    if result["main"] or not launching:
                        check_status(result, self.package, self.owner["uid"], self.url_sha)
                        return result
            time.sleep(0.2)
        raise TimeoutError("foreground activity missing")

    def open(self, url):
        require(self.entered and not self.opened, "one launch per session")
        token = token_for(url)
        self.opened = True
        self.url_sha = sha256(url.encode()).hexdigest()
        self.record("prepared", package=self.package, buildPin=self.pin, urlSha256=self.url_sha)
        self.preflight()
        verify_build(self.local, self.pin)
        args = ["install", "-R", "-t", "--user", "0"]
        self.phase = "installing"
        try:
            result = self.adb(*args, str(self.local / APK))
            require(result.splitlines()[-1:] == ["Success"] and
                    not any(k in result for k in ("Failure", "_FAILED", "Error")), "installation unconfirmed")
        except BaseException:
            # An ambiguous install never grants removal rights.
            absence = None
            try:
                absence = self.shell("pm list packages -u " + self.package) == ""
            finally:
                self.record("unconfirmed", absent=absence)
            raise
        self.installed = True
        self.phase = "binding"
        self.owner = self.identity()
        self.record("installed", args=args, result="Success")
        self.record("confirmed", owner=self.owner)
        require(self.focused(HOME), "foreground changed")
        started = self.shell(f"am start -W --user 0 -n {self.component} --es token {token}")
        require("Status: ok" in started.splitlines() and "Error:" not in started, "activity launch failed")
        self.record("launched", activity=self.activity(launching=True))

    def cleanup(self):
        # HOME is never sent over a third-party window. Even a focus failure
        # must not prevent the independent, identity-guarded removal attempt.
        try:
            if self.owner is not None and self.focused(self.component):
                self.confirm()
                if self.focused(self.component):
                    self.shell(HOME_START)
            for _ in range(12):
                if self.focused(HOME):
                    break
                time.sleep(0.15)
            else:
                raise ValueError("unexpected foreground at cleanup")
            self.record("home", home=HOME)
        finally:
            self.confirm()
            try:
                self.record("reconfirmed", owner=self.owner)
            finally:
                result = self.adb("uninstall", "--user", "0", self.package)
                require(result == "Success", "removal unconfirmed")
                self.vacant()
                self.installed = False
                self.record("removed", result="Success")
                self.record("absent", remaining="")

    def __exit__(self, error, value, traceback):
        self.entered = False
        try:
            try:
                if error is None:
                    require(self.opened and self.phase == "launched", "launch incomplete")
                    self.record("finished", activity=self.activity())
                else:
                    self.record("failed", after=getattr(self, "phase", "enter"), error=error.__name__)
            finally:
                if self.installed:
                    if self.owner is None:
                        self.record("retained", reason="installation not bound to expected UID, path and APK")
                        raise ValueError("ownership not established, removal refused")
                    self.cleanup()
            if error is None:
                (self.out / "session.json").write_bytes(canonical(reconstruct(self.out)))
                verify_session(self.out)
        except BaseException as problem:
            self.record("incomplete", after=getattr(self, "phase", "enter"), error=type(problem).__name__,
                        removalUnconfirmed=self.installed)
            raise


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    print(build(parser.parse_args().out))
