"""Build, sign and verify one self-contained Windows x64 application from an installed SDK."""
from __future__ import annotations

import argparse
from hashlib import file_digest, sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import zipfile


SDK = Path(__file__).absolute().parents[1]
PYTHON = (sys.executable, "-I", "-B", "-S", "-X", "utf8")
MODULE = "Game.Business.dll"
HOST = "Nova.Desktop"
SCHEMA = "nova.application.build.v1"


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def digest(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def read(path, pin):
    raw = path.read_bytes()
    require(sha256(raw).hexdigest() == pin, f"SHA-256 mismatch: {path.name}")
    return json.loads(raw)


def save(path, data):
    with path.open("x", encoding="utf-8", newline="\n") as out:
        json.dump(data, out, sort_keys=True, ensure_ascii=False, allow_nan=False, indent=2)
        out.write("\n")


def command(label, args, *, cwd, env=None, log=None):
    process = subprocess.run(args, cwd=cwd, env=env, stdin=subprocess.DEVNULL,
                             capture_output=True, timeout=600)
    if log is not None:
        with log.open("xb") as stream:
            stream.write(process.stdout + process.stderr)
    if process.returncode:
        reason = (process.stderr or process.stdout).decode("utf-8", "replace").strip()
        raise ValueError(f"{label} exited {process.returncode}: {reason[-2000:]}")
    if log is not None:
        return
    reply = json.loads(process.stdout)
    require(isinstance(reply, dict) and reply.get("ok", True) is True, f"invalid {label} result")
    return reply


def installation(sdk, pin):
    """Check the bootstrap files before delegating the complete inventory to the installed verifier."""
    meta = read(sdk / "application-sdk.json", pin)
    require(meta["schema"] == "nova.application.sdk.v1", "wrong SDK schema")
    for path in ("build/application.py", "kit/verify.py"):
        require(digest(sdk / path) == meta["files"][path], f"SDK changed: {path}")
    reply = command("SDK verification", [*PYTHON, sdk / "kit/verify.py", "--sdk-pin", pin], cwd=sdk)
    require(reply["ok"] and reply["pin"] == pin and reply["sourcePin"] == meta["sourcePin"]
            and reply["runtimePin"] == meta["runtimePin"], "wrong SDK identity")
    return meta


def stage_project(source, target, info, inspect):
    """Copy the reader's exact relative inputs. The original source tree is never built in place."""
    for name, pin in info["files"].items():
        path = target / name
        require(path.is_relative_to(target) and ".." not in path.parts, "source outside project")
        path.parent.mkdir(parents=True, exist_ok=True)
        with (source / name).open("rb") as src, path.open("xb") as dst:
            shutil.copyfileobj(src, dst)
        require(digest(path) == pin, f"source changed: {name}")
    require(inspect(target) == info, "project identity changed in staging")


def content(sdk, meta, project, info, profile, dotnet, target, files):
    reply = command("content", [*PYTHON, sdk / "content/prepare.py", "--project", project,
                    "--profile", profile, "--dotnet", dotnet, "--out", target,
                    "--windows", sdk / "NovaSDK", "--windows-pin", meta["sourcePin"],
                    "--runtime", sdk / "RuntimeSDK", "--runtime-pin", meta["runtimePin"]], cwd=target.parent)
    data = read(target / "content.json", reply["pin"])
    require(data["schema"] == "nova.application.content.v1"
            and (data["namespace"], data["profile"]) == (info["namespace"], profile)
            and data["startup"] == info["application"]["startup"]
            and data["windowsPin"] == meta["sourcePin"] and data["runtimePin"] == meta["runtimePin"],
            "different content project or profile")
    require(files(target / "client") == data["client"] and files(target / "app") == data["files"],
            "content or managed client changed")
    require(data["client"]["Game.Factory.dll"] == data["factoryPin"], "wrong factory")
    return data


def configuration(info, data, sdk_pin):
    app = dict(project=info["namespace"], profile=data["profile"], title=info["application"]["title"],
               width=info["width"], height=info["height"], sdkId=sdk_pin, sourceRevision=info["pin"])
    app.update({k: data[k] for k in ("content", "contentPin", "buildId", "art", "compatibility", "artPin",
                                     "firstGuid", "slots")})
    require(app["art"] == "art" and app["firstGuid"] == info["manifest"]["textures"]["firstGuid"],
            "project texture identity changed")
    if data["profile"] == "preview":
        slots = [slot + ".png" for slot in info["manifest"]["textures"]["slots"]]
        require(app["content"] == "project" and app["contentPin"] is None and app["buildId"] is None
                and app["slots"] == slots and data["files"]["authoring.json"] == data["sessionPin"],
                "preview expects editable content and its original authoring receipt")
        app["authoringPin"] = data["sessionPin"]
    else:
        require(app["content"] == "delivery" and app["contentPin"] == data["files"]["delivery/catalog.json"]
                and app["buildId"] == data["factoryPin"] and app["slots"] is None
                and all(name.startswith(("art/", "delivery/")) for name in data["files"]),
                "player expects packaged content only")
    return app


class Compiler:
    """One offline toolchain and a fresh, private MSBuild directory per application."""

    def __init__(self, work, exe):
        from project_build import _environment, _version
        self.work, self.exe = work, exe
        self.version = _version(work, exe, target=True)
        self.env = _environment(work, exe)
        (work / "NuGet.Config").write_bytes(
            b"<configuration><packageSources><clear/></packageSources></configuration>")

    def issue(self, key, action, *options):
        return command("issuer " + action, [self.exe, self.work / "compiled/issuer/Nova.Issuer.dll",
                       action, "--key", key, *options], cwd=self.work, env=self.env)

    def compile(self, label, project, *props, profile=None, expected=None):
        target = self.work / "compiled" / label
        preview = profile == "preview"
        args = ["-m:1", "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false",
                "-p:ImportDirectoryBuildTargets=false", "-p:ImportDirectoryPackagesProps=false",
                "-p:NuGetAudit=false", "-p:Deterministic=true", "-p:PathMap=" + str(self.work) + "=/_",
                "-p:DebugType=" + ("embedded" if preview else "none"),
                "-p:DebugSymbols=" + ("true" if preview else "false"), *props]
        if profile:
            args.append("-p:Profile=" + profile)
            report = command(label + " compile inputs", [self.exe, "msbuild", project, "-nologo",
                             "-p:Configuration=Release", "-getItem:Compile",
                             "-getProperty:NovaPackOnly,DefineConstants", *args], cwd=self.work, env=self.env)
            properties = report["Properties"]
            require(properties["NovaPackOnly"].lower() == str(not preview).lower()
                    and ("NOVA_PACK_ONLY" in properties["DefineConstants"].split(";")) == (not preview),
                    f"{label} reader profile mismatch")
            actual = sorted(Path(i["FullPath"]).resolve().relative_to(self.work).as_posix()
                            for i in report["Items"]["Compile"])
            if expected is not None:
                require(actual == sorted("game/" + path for path in expected), "business compile list mismatch")
            save(self.work / (label + ".inputs.json"), dict(sources=actual, properties=properties))
        action = "publish" if label == "host" else "build"
        command(label, [self.exe, action, project, "-c", "Release", "--output", target,
                "--configfile", self.work / "NuGet.Config", "--artifacts-path", self.work / "obj" / label,
                "--disable-build-servers", *args], cwd=self.work, env=self.env, log=self.work / (label + ".log"))
        return target


def collect(sdk, work, app, files, info, data, config):
    """Only copy pinned runtime files. Build logs, tools, source and authoring outputs stay in work/."""
    profile, name = config["profile"], info["name"]
    host = work / "compiled/host"
    native = sdk / "native" / profile
    output = files(host)
    required = {HOST + ext for ext in (".exe", ".dll", ".deps.json", ".runtimeconfig.json")}
    require(required <= output.keys() <= required | data["client"].keys(), "unexpected host output")
    require(all(output[k] == data["client"][k] for k in output.keys() - required), "mixed client assemblies")
    require(files(work / "content/client") == data["client"], "managed client changed during compilation")
    require(files(work / "content/app") == data["files"], "content changed during compilation")
    expected = {}

    def add(src, dest, pin):
        require(dest not in expected, f"duplicate output: {dest}")
        target = app / dest
        target.parent.mkdir(parents=True, exist_ok=True)
        with src.open("rb") as source, target.open("xb") as sink:
            shutil.copyfileobj(source, sink)
        expected[dest] = pin

    for key in required:
        add(host / key, name + ".exe" if key.endswith(".exe") else key, output[key])
    for folder, table in ((work / "content/client", data["client"]), (work / "content/app", data["files"]),
                          (native, files(native))):
        for key, pin in table.items():
            add(folder / key, key, pin)
    for folder in ("runtime", "licenses"):
        for key, pin in files(sdk / folder).items():
            add(sdk / folder / key, folder + "/" + key, pin)
    for path in ("nova.project.json", "Application/application.json"):
        add(work / "game" / path, "declarations/" + Path(path).name, info["files"][path])
    require({"NovaSurface.dll", "NovaEffects.dll", "runtime/host/fxr/10.0.16/hostfxr.dll",
             "runtime/shared/Microsoft.NETCore.App/10.0.16/coreclr.dll"} <= expected.keys(), "incomplete runtime")
    save(app / "application.json", config)
    expected["application.json"] = digest(app / "application.json")
    require(files(app) == expected, "staged application changed")
    return expected


def archive(root, path, folder, files, *, create):
    """Zip exactly one directory. Re-read all entries before a build can be accepted."""
    entries = [(folder + "/" + key, key) for key in sorted(files)]
    if create:
        with zipfile.ZipFile(path, "x") as writer:
            for name, rel in entries:
                entry = zipfile.ZipInfo(name)
                entry.create_system = 3
                entry.external_attr = 0o100644 << 16
                writer.writestr(entry, (root / rel).read_bytes(), compress_type=zipfile.ZIP_DEFLATED,
                                compresslevel=6)
    with zipfile.ZipFile(path) as reader:
        require(reader.namelist() == [name for name, rel in entries], "archive member mismatch")
        for name, rel in entries:
            with reader.open(name) as stream:
                require(file_digest(stream, "sha256").hexdigest() == files[rel], f"archive changed: {rel}")
    return dict(file=path.name, pin=digest(path), files=len(files), bytes=path.stat().st_size)


def summary(report, pin):
    return dict(ok=True, name=report["name"], profile=report["profile"], pin=pin,
                manifestPin=report["manifestPin"], archive=report["archive"])


def check(args, api):
    folder = api.plain_path(args.check)
    report = read(api.plain_path(folder / "build.json"), args.pin)
    require(report["schema"] == SCHEMA and report["sdkPin"] == args.sdk_pin, "different build SDK")
    app = folder / "app"
    files = api.plain_files(app)
    api._match(files, report["files"], "installed application")
    require(files["business/manifest.json"] == report["manifestPin"], "manifest pin mismatch")
    path = api.plain_path(folder / report["archive"]["file"])
    require(path.parent == folder and archive(app, path, report["name"], files, create=False) == report["archive"],
            "archive identity mismatch")
    return summary(report, args.pin)


def fresh(api, path, *inputs):
    out = api.plain_path(path, missing=True)
    require(not os.path.lexists(out), "use a fresh output directory")
    api._separate(out, SDK.resolve(), *inputs)
    markers = ("nova.project.json", "application-sdk.json", "sdk.json", "build.json", "receipt.json")
    require(not any((p / name).is_file() for p in out.parents for name in markers),
            "choose a directory outside an existing project, SDK or application")
    return out


def compiler_for(work, exe):
    # The issuer shares the manifest format with the host. Neither compiles inside the installation.
    for folder in ("host", "signing"):
        shutil.copytree(SDK / folder, work / folder)
    compiler = Compiler(work, exe)
    compiler.compile("issuer", work / "signing/Issuer.csproj")
    return compiler


def initialize(args, api):
    exe = api.plain_path(args.dotnet)
    location = fresh(api, args.init_signer, exe.parent)
    work = location / "work"
    work.mkdir(parents=True)
    compiler = compiler_for(work, exe)
    key = location / "issuer.bin"
    result = compiler.issue(key, "init")
    require(result == compiler.issue(key, "public"), "issuer readback failed")
    return dict(ok=True, trust=result["trust"], key=key.name)


def build(args, api, meta):
    from project_source import inspect_project
    sdk = SDK.resolve(strict=True)
    source, exe, key = map(api.plain_path, (args.project, args.dotnet, args.signer))
    out = fresh(api, args.out, source, exe.parent, key)
    api._separate(source, sdk, key)
    api._separate(key, sdk)
    require(key.is_file() and exe.is_file(), "expected dotnet and local signing key files")
    profile = args.profile
    info = inspect_project(source)
    require(info["business"] == "A", "expected the bundled business")
    out.mkdir(parents=True)
    app, work = out / "app", out / "work"
    work.mkdir()
    game = work / "game"
    stage_project(source, game, info, inspect_project)
    data = content(sdk, meta, game, info, profile, exe, work / "content", api.plain_files)
    config = configuration(info, data, args.sdk_pin)
    compiler = compiler_for(work, exe)
    trust = compiler.issue(key, "public")["trust"]
    props = ["-p:TypeBin=" + str(work / "content/client"), "-p:Presentation=" + str(work / "content/client"),
             "-p:NovaProject=" + info["namespace"]]
    host = compiler.compile("host", work / "host/Nova.Desktop.csproj", *props,
                            "-p:NovaTrust=" + trust, profile=profile)
    module = compiler.compile("module", game / "Application/Business.csproj", *props, "-p:HostBin=" + str(host),
                              "-p:NovaHostPin=" + digest(host / (HOST + ".dll")),
                              profile=profile, expected=info["sources"]) / MODULE
    require(inspect_project(game) == info == inspect_project(source), "game changed during compilation")
    expected = collect(sdk, work, app, api.plain_files, info, data, config)
    require(installation(sdk, args.sdk_pin) == meta, "SDK changed during compilation")
    issued = compiler.issue(key, "sign", "--app", app, "--module", module, "--sdk", args.sdk_pin)
    files = api.plain_files(app)
    expected.update({"business/" + MODULE: digest(module), "business/manifest.json": issued["manifestSha256"],
                     "business/manifest.sig": digest(app / "business/manifest.sig")})
    require(issued["version"] == "A" and issued["trust"] == trust and files == expected
            and digest(module) == issued["moduleSha256"],
            "signed application changed")
    path = out / f'{info["name"]}-{profile}-win-x64.zip'
    packed = archive(app, path, info["name"], files, create=True)
    require(api.plain_files(app) == files and inspect_project(source) == info, "source or app changed during export")
    report = dict(schema=SCHEMA, sdkPin=args.sdk_pin, runtimePin=meta["runtimePin"], windowsPin=meta["sourcePin"],
                  dotnetSdk=compiler.version, target="windows-x64", backend="D3D12", name=info["name"],
                  profile=profile, project=info["namespace"], sourceRevision=info["pin"], sources=info["sources"],
                  inputs=info["files"], configuration=config, contentPin=digest(work / "content/content.json"),
                  sessionPin=data["sessionPin"], presentationPin=data["presentationPin"], typeDigest=data["digest"],
                  hostPin=files[HOST + ".dll"], manifestPin=issued["manifestSha256"], modulePin=issued["moduleSha256"],
                  baselinePin=issued["baselineSha256"], trust=trust, business=issued["version"], files=files,
                  archive=packed)
    save(out / "build.json", report)
    return summary(report, digest(out / "build.json"))


class Once(argparse.Action):
    def __call__(self, parser, namespace, values, option_string=None):
        if getattr(namespace, self.dest) is not None:
            parser.error(f"pass {option_string} exactly once")
        setattr(namespace, self.dest, values)


def arguments(argv):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in ("project", "out", "dotnet", "signer", "check", "init-signer"):
        parser.add_argument("--" + key, type=Path, action=Once)
    parser.add_argument("--profile", choices=("preview", "pack"), action=Once)
    parser.add_argument("--sdk-pin", required=True, action=Once)
    parser.add_argument("--pin", action=Once)
    args = parser.parse_args(argv)
    inputs = (args.project, args.out, args.dotnet, args.signer, args.profile)
    if args.init_signer is not None:
        if not args.dotnet or any((args.project, args.out, args.signer, args.check, args.profile, args.pin)):
            parser.error("initialization takes only --sdk-pin, --dotnet and --init-signer")
    elif args.check is not None:
        if not args.pin or any(inputs):
            parser.error("verification takes only --sdk-pin, --check and --pin")
    elif not all(inputs) or args.pin is not None:
        parser.error("supply --sdk-pin, --project, --out, --dotnet, --signer and --profile")
    return args


def run(argv):
    args = arguments(argv)
    meta = installation(SDK, args.sdk_pin)
    # Reuse the installed path checks, project reader and pinned offline compiler environment.
    sys.path[:0] = [str(SDK / path) for path in ("NovaSDK/tools/cli/install", "source",
                    "RuntimeSDK/Authoring/ProjectSDK/tools/binding_generator")]
    import build_game
    if args.init_signer is not None:
        return initialize(args, build_game)
    return check(args, build_game) if args.check is not None else build(args, build_game, meta)


if __name__ == "__main__":
    try:
        print(json.dumps(run(sys.argv[1:]), ensure_ascii=False))
    except (OSError, ValueError, ImportError, KeyError, TypeError, zipfile.BadZipFile,
            subprocess.TimeoutExpired) as error:
        print(json.dumps(dict(ok=False, error=str(error)), ensure_ascii=False), file=sys.stderr)
        sys.exit(2)
