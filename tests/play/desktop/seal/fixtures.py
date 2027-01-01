"""Synthetic non-executable fixtures. Never read a real signing key, client or game."""
import base64
from datetime import datetime, timedelta, timezone
from hashlib import sha256
import json
import os
from pathlib import Path
import subprocess
import zipfile


def encode(data):
    return json.dumps(data, ensure_ascii=True, separators=(",", ":")).encode()


def hash_of(data):
    return sha256(data).hexdigest()


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    return hash_of(data)


def stamp(path, when):
    os.utime(path, (when.timestamp(), when.timestamp()))


def _candidate(root, name, profile, trust, sdk):
    tag, project = name + "-" + profile, name.lower()
    preview = profile == "preview"
    original = dict(namespace=project, application=dict(project=name + ".csproj"),
                    textures=dict(themes=["p", "q"], slots=[str(i) for i in range(16)], firstGuid="0001"))
    app = dict(name=name, namespace=project, business="A", width=2, height=2,
               module="Game.Business.dll", entry="Project.Game")
    inputs = {"nova.project.json": hash_of(encode(original)), "Application/application.json": hash_of(encode(app))}
    sources = ["Application/Game/Rule.cs", "Scripts/Game.cs"]
    inputs.update({k: hash_of(k.encode()) for k in sources})
    art = {f"{i}.png": hash_of(bytes([i])) for i in range(16)}
    inputs.update({f"Assets/{t}/{p}": v for t in ("p", "q") for p, v in art.items()})
    revision = hash_of(json.dumps(inputs, sort_keys=True, separators=(",", ":")).encode())
    cfg = dict(project=project, profile=profile, width=2, height=2, art="art", firstGuid="0001",
               sdkId=sdk, sourceRevision=revision)
    # These buffers are intentionally not PE files or game assets. The tests exercise the
    # separate, read-only verifier. Only the signed manifest is a real cryptographic fixture.
    data = {name + ".exe": b"not an executable", "declarations/application.json": encode(app),
            "declarations/nova.project.json": encode(original)}
    for lib in ("Nova.Desktop", "Nova.Language", "Nova.Scene", "Nova.Assets", "Nova.SceneAssets", "SceneClient",
                "Nova.Ui", "Nova.Effects", "Nova.Composition", "Game.Factory", "Game.Types", "NovaSurface",
                "NovaEffects"):
        data[lib + ".dll"] = (lib + ("-" + tag if lib in ("Nova.Assets", "Nova.Desktop") else "")).encode()
    for path in ("host/fxr/10/hostfxr", "shared/Microsoft.NETCore.App/10/hostpolicy",
                 "shared/Microsoft.NETCore.App/10/clrjit", "shared/Microsoft.NETCore.App/10/coreclr"):
        data["runtime/" + path + ".dll"] = path.encode()
    types = hash_of(name.encode())
    if preview:
        data.update({f"art/{i}.png": bytes([i]) for i in range(16)})
        data["NovaDirectPreview.dll"] = b"preview"
        data["project/types.json"] = name.encode()
        data["authoring.json"] = encode(dict(profile=profile, namespace=project, digest=types,
                                             files=dict(client={"Nova.Assets.dll": hash_of(data["Nova.Assets.dll"])})))
        cfg.update(content="project", slots=list(art), buildId=None, contentPin=None,
                   authoringPin=hash_of(data["authoring.json"]),
                   artPin=hash_of(json.dumps(art, sort_keys=True, separators=(",", ":")).encode() + b"\n"))
    else:
        shipping = dict(profile="shipping", target="windows")
        factory = hash_of(data["Game.Factory.dll"])
        packs = {}
        for group in ("startup", "onDemand"):
            data["art/" + group + ".pack"] = group.encode()
            packs[group] = {"sha256": hash_of(group.encode())}
        data["art/catalog.json"] = b"{}"
        data["art/delivery.json"] = encode(dict(shipping, linked=False, packs=packs, contentRevision=hash_of(b"{}")))
        data["delivery/catalog.json"] = encode(dict(shipping, namespace=project, buildId=factory,
                                                    declarations=dict(sha256=types)))
        cfg.update(content="delivery", slots=None, buildId=factory, contentPin=hash_of(data["delivery/catalog.json"]),
                   artPin=hash_of(data["art/delivery.json"]))
    data["application.json"] = encode(cfg)
    dep = {k: hash_of(v) for k, v in data.items()}
    baseline = dict(application=project, profile=profile, target="win-x64", runtime="10", backend="CoreCLR",
                    sdk=sdk, trust=trust, files=dep)
    data["business/Game.Business.dll"] = tag.encode()
    # Match System.Text.Json's escaping of plus signs in the SPKI.
    render = lambda obj: encode(obj).replace(b"+", b"\\u002B")
    manifest = dict(schema="nova.business.v1", version="A", entry="Project.Game", moduleSha256=hash_of(tag.encode()),
                    baselineSha256=hash_of(render(baseline)), baseline=baseline)
    raw = data["business/manifest.json"] = render(manifest)
    build = dict(schema="nova.application.build.v1", sdkPin=sdk, runtimePin=sdk, windowsPin=sdk,
                 dotnetSdk="10.0.405", target="windows-x64", backend="D3D12", name=name, profile=profile,
                 project=project, sourceRevision=revision, sources=sources, inputs=inputs, configuration=cfg,
                 contentPin=sdk, sessionPin=sdk, presentationPin=sdk, typeDigest=types, hostPin=dep["Nova.Desktop.dll"],
                 manifestPin=hash_of(raw), modulePin=manifest["moduleSha256"], baselinePin=manifest["baselineSha256"],
                 trust=trust, business="A")
    return data, build


def _capture(folder, root, game, when, reference):
    profile, name = game["profile"], game["name"]
    preview, pid = profile == "preview", 17 + int(profile == "preview")
    exe = root / (name + ".exe")
    health = dict(schema="nova.business.health.v1", pid=pid, submission=1, attempt=None, recovery=None, version="A",
                  startUtc=when.isoformat(), confirmUtc=when.isoformat(), entry="Project.Game", profile=profile,
                  application=game["project"], moduleSha256=game["modulePin"], manifestSha256=game["manifestPin"],
                  baselineSha256=game["baselinePin"])
    health_pin = write(folder / "health.json", encode(health))
    files = game["files"]
    loaded = {Path(k).name.lower(): k for k in files if k.endswith(".exe") or k.startswith("runtime/") or
              k in ("NovaSurface.dll", "NovaDirectPreview.dll")}
    modules = {k: str(root / v) for k, v in loaded.items()}
    modules.update({"d3d12.dll": "C:/OS/d3d12.dll", "dxgi.dll": "C:/OS/dxgi.dll"})
    probe = dict(pid=pid, profile=profile, utc=when.isoformat(), modules=modules,
                 modulePins={k: files[v] for k, v in loaded.items()}, ports=dict(tcp4=0, tcp6=0, udp4=0, udp6=0))
    trace = dict(pid=pid, app=str(root), exePin=files[exe.name], canvas=[2, 2], size=[2, 2],
                 healthFile="health.json", health=health, healthPin=health_pin,
                 startedUtc=when.isoformat(), endedUtc=when.isoformat(), steps=[])
    op = "action" if preview else "op"
    if preview:
        host = dict(sha256=game["hostPin"], moduleSha256=game["modulePin"], baselineSha256=game["baselinePin"],
                    manifestSha256=game["manifestPin"])
        trace.update(exe=str(exe), start=dict(pid=pid, host=host, phaseX=0, phaseY=0, divisor=1),
                     closed=True, returncode=0, probe=probe, frames=[])
    else:
        trace.update(argv=[str(exe)], ok=True, profile=profile, observations=[probe, probe], exitCode=0,
                     manifestPin=game["manifestPin"], modulePin=game["modulePin"])
    for i, label in enumerate(("before", "result"), 1):
        if i == 2:
            trace["steps"].extend([{op: "down"}, {op: "up"}])
        filename = label + ".ppm"
        image = b"P6\n2 2\n255\n" + bytes([i]) * 12
        digest = write(folder / filename, image)
        trace["steps"].append(dict({op: "capture"}, file=filename, sha256=digest))
        if preview:
            shot = label + ".rgba"
            raw_pin = write(folder / "output" / shot, bytes([i]) * 16)
            device = dict(completion=i, submitted=1, presented=1, readback=1, vendor=1, adapter=1)
            trace["frames"].append(dict(number=i, screen=digest, file=filename, filename=shot,
                                        sha256=raw_pin, receipt=device, gpu=device))
    capture_pin = write(folder / "capture.json", encode(trace))
    report = dict(game=name, profile=profile, ok=True, cases=dict(case=dict(capturePin=capture_pin)), oracle=reference)
    write(folder / "report.json", encode(report))


def fixtures(root):
    """The signer lives for one test setup. Only public SPKI and signatures leave it."""
    now = datetime.now(timezone.utc) - timedelta(seconds=5)
    sdk = hash_of(b"synthetic SDK")
    games = ("Dawn", "Dusk")
    oracle = dict(business="A", source={name.lower(): hash_of(name.encode()) for name in games})
    actions = [dict(game=name, steps=[{"tap": "control"}]) for name in games]
    reference = {"expected.json": write(root / "expected.json", encode(oracle)),
                 "actions.json": write(root / "actions.json", encode(actions))}
    for name in reference:
        stamp(root / name, now - timedelta(seconds=5))
    command = r"""
$ErrorActionPreference='Stop'
$signer = [Security.Cryptography.ECDsa]::Create([Security.Cryptography.ECCurve+NamedCurves]::nistP256)
try {
    [Console]::WriteLine([Convert]::ToBase64String($signer.ExportSubjectPublicKeyInfo()))
    while ($null -ne ($line = [Console]::ReadLine())) {
        $raw = [Convert]::FromBase64String($line)
        $sig = $signer.SignData($raw,[Security.Cryptography.HashAlgorithmName]::SHA256,
                                [Security.Cryptography.DSASignatureFormat]::IeeeP1363FixedFieldConcatenation)
        [Console]::WriteLine([Convert]::ToBase64String($sig))
    }
} finally { $signer.Dispose() }
"""
    archives = root / "archives"
    archives.mkdir()
    with subprocess.Popen(["pwsh", "-NoProfile", "-NonInteractive", "-Command", command], cwd=root,
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, encoding="ascii") as process:
        trust = process.stdout.readline().strip()
        index = dict(sdkPin=sdk, trustPin=hash_of(base64.b64decode(trust)), oracle="expected.json",
                     actions="actions.json", oraclePin=reference["expected.json"], actionsPin=reference["actions.json"],
                     entries=[])
        for name in games:
            for profile in ("preview", "pack"):
                data, build = _candidate(root, name, profile, trust, sdk)
                process.stdin.write(base64.b64encode(data["business/manifest.json"]).decode() + "\n")
                process.stdin.flush()
                data["business/manifest.sig"] = base64.b64decode(process.stdout.readline())
                base = root / (name + "-" + profile)
                install = base / "安装"
                files = {k: write(install / k, v) for k, v in data.items()}
                archive = archives / f"{name}-{profile}-win-x64.zip"
                with zipfile.ZipFile(archive, "x") as out:
                    for key, value in data.items():
                        out.writestr(name + "/" + key, value)
                build.update(files=files, archive=dict(file=archive.name, pin=hash_of(archive.read_bytes()),
                                                       bytes=archive.stat().st_size, files=len(data)))
                path = archives / (base.name + ".json")
                receipt = write(path, encode(build))
                stamp(path, now - timedelta(seconds=1))
                _capture(base, install, build, now, reference)
                index["entries"].append(dict(build=str(path), buildPin=receipt, install=str(install),
                                             report=str(base / "report.json"), capture=str(base / "capture.json"),
                                             valid="result"))
        process.stdin.close()
        if process.wait(timeout=20):
            raise RuntimeError("signature fixture unavailable")
    return index
