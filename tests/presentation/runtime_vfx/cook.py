"""Bake real script-play fixtures through the production asset compiler."""
import argparse
import copy
import json
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/asset_baker"))
sys.path.insert(0, str(ROOT / "tests/presentation/integration"))
from verify import _make_solid_png
from nova_baker.effect_hook import validate_nef1_envelope


def check_shapes(cli, out, original, quad):
    out.mkdir()
    node = quad["emitters"][0]
    for name, emitters, gpu in (
        ("delayed", [{**node, "bursts": [{"time": 0.125, "count": 1}]}], False),
        ("curve", [original["emitters"][0]], False),
        ("two_bursts", [{**node, "bursts": [{"time": 0, "count": 1}, {"time": 0.25, "count": 1}]}], False),
        ("cascade", original["emitters"], False),
        ("trail", [original["emitters"][3]], False),
        ("count65", [{**node, "maxParticles": 65, "bursts": [{"time": 0, "count": 65}]}], True),
        ("count4097", [{**node, "maxParticles": 4097, "bursts": [{"time": 0, "count": 4097}]}], False),
    ):
        src = out / f"{name}.json"
        blob = out / f"{name}.nbl"
        src.write_text(json.dumps({**quad, "emitters": emitters}))
        subprocess.run([str(cli), "compile", str(src), str(blob), "--live-burst"], check=True)
        body = blob.read_bytes()[4:]
        offset, count = validate_nef1_envelope(body)["sections"]["V"]
        rows = [body[offset + i * 40:offset + (i + 1) * 40] for i in range(count)]
        paths = {row[2] for row in rows}
        if paths != ({1, 4} if gpu else {1}) or any(row[2] == 4 and row[4:8] != b"\x01SRB" for row in rows):
            raise RuntimeError(f"unexpected paths for {name} {paths}")
        print(f"{name} paths={sorted(paths)}")
        timed = out / f"{name}-timed.nbl"
        subprocess.run([str(cli), "compile", str(src), str(timed), "--live-timed"], check=True)
        data = timed.read_bytes()[4:]
        off, n = validate_nef1_envelope(data)["sections"]["V"]
        compute_ids = [data[i + 4:i + 8] for i in range(off, off + n * 40, 40) if data[i + 2] == 4]
        expected = [b"\x01MIT"] if name in ("delayed", "trail") else ([b"\x01SRB"] if gpu else [])
        if compute_ids != expected:
            raise RuntimeError(f"unexpected timed layout for {name} {compute_ids}")


def prepare(cli, out):
    fixtures = ROOT / "tests/presentation/contracts/fixtures"
    baker = ROOT / "tools/asset_baker/baker.py"
    source = json.loads((fixtures / "effect_four_node_v2.json").read_text(encoding="utf-8"))
    for name, index in (("delayed", 0), ("ring", 3), ("wide", 0), ("quad", 0), ("trail", 3)):
        folder = out / name
        src = folder / "src"
        src.mkdir(parents=True)
        emitter = copy.deepcopy(source["emitters"][index])
        if index == 0:
            emitter.pop("alpha")
            emitter["velocity"] = [120, 0]
            emitter["size"] = [900 if name == "wide" else 30, 10]
            emitter["angularVelocity"] = 1
        if name in ("delayed", "ring"):
            emitter["bursts"][0]["time"] = 0.025
            emitter["lifetime"] = 0.125
        if name == "ring":
            emitter["outputs"][0]["history"].update(capacity=4, spacing=2, keepTail=False)
        effect = {**source, "emitters": [emitter]}
        draw = emitter["outputs"][0]
        material = {"schema": 1, "asset": draw["material"], "materialId": "vfx.pma",
                    "passId": "pma.quad_trail", "blend": "Premul", "fields": []}
        specs = []
        for filename, kind, guid, data in (
            ("particle.png", "Texture", draw["texture"], _make_solid_png(4, 4, (255, 255, 255, 255))),
            ("particle.mat.json", "Material", draw["material"], json.dumps(material).encode()),
            ("particle.effect.json", "Effect", source["assetGuid"], json.dumps(effect).encode()),
        ):
            (src / filename).write_bytes(data)
            specs.append({"path": filename, "kind": kind, "guid": guid})
        reg = folder / "batch.json"
        reg.write_text(json.dumps(specs))
        subprocess.run([sys.executable, "-B", str(baker), "register-batch", str(src), str(reg)], check=True)
        for profile in ("windows_d3d12", "web_webgl2", "android_vulkan", "android_gles3", "ios_metal"):
            if name in ("wide", "delayed", "ring") and profile not in ("windows_d3d12", "android_vulkan", "ios_metal"):
                continue
            subprocess.run([sys.executable, "-B", str(baker), "cook-presentation", str(src),
                            "--output", str(folder / profile), "--cache", str(folder / "cache"),
                            "--profile", profile, "--root", source["assetGuid"],
                            "--effect-compiler", str(cli), "--effect-compiler-protocol", "p12_cli"], check=True)
        if name in ("delayed", "ring", "trail"):
            for profile in (p for p in folder.iterdir() if (p / "payloads.nbl").is_file()):
                expected = profile.name in ("windows_d3d12", "android_vulkan", "ios_metal")
                if (b"\x01MIT" in (profile / "payloads.nbl").read_bytes()) != expected:
                    raise RuntimeError(f"unexpected timed layout for {profile}")
        if name == "quad":
            gpu_bytes = (folder / "windows_d3d12/payloads.nbl").read_bytes()
            cpu_bytes = (folder / "web_webgl2/payloads.nbl").read_bytes()
            if gpu_bytes == cpu_bytes or b"\x01SRB" not in gpu_bytes or b"\x01SRB" in cpu_bytes:
                raise RuntimeError("unexpected burst layout selection")
            for profile in ("android_vulkan", "ios_metal", "android_gles3"):
                if (b"\x01SRB" in (folder / profile / "payloads.nbl").read_bytes()) != (profile != "android_gles3"):
                    raise RuntimeError(f"unexpected burst layout for {profile}")
            test = subprocess.run([str(cli), "compile", str(src / "particle.effect.json"), str(folder / "bad.nbl"),
                                   "--live-burst", "--test-reflection"], check=False)
            if test.returncode != 2 or (folder / "bad.nbl").exists():
                raise RuntimeError("production burst and test reflection were not rejected together")
            check_shapes(cli, out / "shapes", source, effect)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("cli", type=Path)
    parser.add_argument("out", type=Path)
    args = parser.parse_args()
    prepare(args.cli.resolve(), args.out.resolve())
