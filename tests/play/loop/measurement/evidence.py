"""Check PLLOOP-04 link evidence and, separately, an optional GPU campaign."""
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys

from metrics import FRAMES, GAMES, MODES, digest, require, same


SOURCE = {
    "engine/library/direct/direct.cpp": ("world::DrawFrame request",),
    "engine/rendering/library/src/graphics.cpp": (
        "SubmitDirect(Display& d, const world::DrawFrame&",
        "DrawObserved(Display& d, world::Store&",
        "world::SubmitDraws(worlds,",
    ),
}


def preserve_sources(repo, inputs):
    for path in SOURCE:
        target = inputs / path
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(repo / path, target)


def symbols(link_map):
    # A DrawFrame or Version value in a function signature is not a World
    # service. Count linked function definitions, excluding unwind records.
    functions = {}
    for line in link_map.splitlines():
        fields = line.split()
        if (len(fields) >= 5 and fields[3] == "f"
                and re.fullmatch(r"[A-Fa-f0-9]{4}:[A-Fa-f0-9]{8,16}", fields[0])):
            functions[fields[1]] = fields[-1]
    require(functions, "Missing MSVC function definitions")
    world = {key: obj for key, obj in functions.items()
             if re.search(r"Store@world@|WorldService@world@|SubmitDraws@world@|ReadSnapshot@world@", key)
             or re.search(r"(?i)(?:^|[/\\])(?:nova_)?world(?:\.lib)?:", obj)}
    return dict(
        functions=len(functions), worldFunctions=len(world),
        worldExamples=sorted(world)[:4],
        direct=any(k.startswith("?Draw@direct@nova") for k in functions),
        graphics=any(k.startswith("?Draw@graphics@nova") for k in functions),
        observed=any(k.startswith("?DrawObserved@graphics@nova") for k in functions),
    )


def dependencies(binaries):
    receipt = json.loads((binaries.parent / "dependencies.json").read_bytes())
    batch = json.loads((binaries.parent / "batch.json").read_bytes())
    require(batch["schema"] == "nova.play.batch.v1" and batch["firstDifference"] is None
            and batch["dependenciesSha256"] == digest(binaries.parent / "dependencies.json")
            and batch["sdkPin"] == receipt["sdkPin"] and batch["projectPin"] == receipt["projectPin"],
            "Batch producer and link receipts do not match")
    for game in GAMES:
        require(batch["games"][game]["inputSha256"] == digest(binaries.parent / game / "input.bin"),
                f"Different capture for {game}")
    libraries = {p.name: digest(p) for p in binaries.glob("*.dll")}
    require(libraries == receipt["managed"], "Different managed assembly or native bridge")
    missing = (binaries / "observe.without-world.txt").read_text(encoding="utf-8")
    require(missing.strip(), "Missing full graphics control")
    require("nova_world.lib" not in missing.splitlines()[0] and "LNK2019" in missing
            and "SubmitDraws" in missing and "world" in missing, "Missing full graphics link failure")
    evidence = {}
    for name in ("native", "direct", "Bridge", "observe"):
        expected = receipt["native"][name]
        suffixes = ("map", "deps.json", "link.txt", "imports.txt", "obj", "dll" if name == "Bridge" else "exe")
        require({suffix: digest(binaries / f"{name}.{suffix}") for suffix in suffixes} == expected["files"],
                f"Different link artifacts for {name}")
        path = binaries / (name + ".map")
        text = path.read_text(encoding="utf-8-sig", errors="replace")
        mapped = symbols(text)
        mapped["worldValues"] = [name for name in ("DrawRecord", "DrawRun")
                                  if f"U{name}@world@nova@@" in text]
        deps = binaries / (name + ".deps.json")
        unit = json.loads(deps.read_bytes())["Data"]
        headers = sorted({Path(p.replace("\\", "/")).name for p in unit["Includes"] if p.lower().endswith(".hpp")})
        command = (binaries / (name + ".link.txt")).read_text(encoding="utf-8")
        imports = (binaries / (name + ".imports.txt")).read_text(encoding="utf-8")
        dlls = sorted(set(re.findall(r"(?im)^[ \t]*([^\s]+\.dll)[ \t]*\r?$", imports)))
        require(dlls and not any(lib.lower() in ("coreclr.dll", "hostfxr.dll", "clr.dll") for lib in dlls),
                f"Unexpected native imports for {name}")
        mapped.update(mapSha256=digest(path), depsSha256=digest(deps), novaHeaders=headers,
                      source=Path(unit["Source"].replace("\\", "/")).name, imports=dlls)
        require(mapped["direct"] == expected["directDraw"]
                and bool(mapped["worldFunctions"]) == expected["worldStore"], f"Map differs from receipt for {name}")
        if name in ("direct", "Bridge"):
            require(mapped["direct"] and len(mapped["worldValues"]) == 2
                    and not mapped["worldFunctions"] and not mapped["graphics"]
                    and not mapped["observed"] and "direct.hpp" in headers and "world.hpp" not in headers
                    and "nova_world.lib" not in command and "nova_direct.lib" in command,
                    f"Wrong direct link closure for {name}")
        else:
            require(mapped["worldFunctions"] and "world.hpp" in headers and "nova_world.lib" in command,
                    f"Expected World producer in {name}")
            if name == "observe":
                require(mapped["graphics"] or mapped["observed"], "Missing full graphics control")
        evidence[name] = mapped
    sources = {}
    for relative, snippets in SOURCE.items():
        path = binaries.parent / relative
        lines = path.read_text(encoding="utf-8").splitlines()
        matches = {part: [i for i, line in enumerate(lines, 1) if part in line] for part in snippets}
        require(all(matches.values()), f"Reassess E8 source evidence in {relative}")
        sources[relative] = dict(sha256=digest(path), matches=matches)
    return dict(linkMaps=evidence, e8Source=sources, missingWorld="LNK2019 SubmitDraws",
                sdkPin=receipt["sdkPin"], projectPin=receipt["projectPin"])


def check_lifetime(game, record):
    limits = {"frames": 10, "payloadBytes": 51_200, "leases": 160}
    require(record["limits"] == limits and record["heldFrames"] == 10 and record["peak"]["frames"] == 10,
            f"Wrong in-flight limits or delay for {game}")
    for field in limits:
        peak, final = record["peak"][field], record["final"][field]
        require(type(peak) is int and 0 < peak <= limits[field] and type(final) is int and final == 0,
                f"GPU limit or cleanup failure for {game} {field}")
    adapter = record["adapter"]
    require(isinstance(adapter, dict) and all(type(adapter.get(k)) is int and adapter[k] > 0
                                            for k in ("vendor", "device")), f"No adapter for {game}")
    require(record["rejected"] == {"full": "Capacity", "last": "Stale"}, f"Wrong rejections for {game}")
    require(type(record["completionChecks"]) is int and record["completionChecks"] > 0,
            f"No completion checks for {game}")
    change = record["sceneChange"]
    require(1 <= change["frame"] <= 10 and change["from"] != change["to"], f"No scene change for {game}")


def inflight(path, cpu, pin=None):
    """Correlate CPU captures with an independently verified device campaign."""
    path = path.resolve(strict=True)
    require(path.name == "summary.json" and pin and digest(path) == pin, "Expected the original GPU summary pin")
    data = json.loads(path.read_bytes())
    require(data["schema"] == "nova.play.inflight.v1" and data["backend"] == "D3D12",
            "Expected an independent D3D12 in-flight report")
    result = dict(sha256=pin, backend=data["backend"], games={})
    for game in GAMES:
        record = data["games"][game]
        check_lifetime(game, record)
        expected = cpu["games"][game]["inputSha256"]
        require(record["inputSha256"] == expected, f"Different GPU capture for {game}")
        require(record["capturedFrames"] == list(range(1, FRAMES + 1)), f"Incomplete frame list for {game}")
        routes = record["routes"]
        for mode in MODES:
            require(routes[mode]["framesSha256"] == expected, f"Different GPU workload for {game} {mode}")
            frames = routes[mode]["rgbaSha256"]
            require(len(frames) == FRAMES and len(set(frames)) > 1
                    and all(re.fullmatch(r"[0-9a-f]{64}", s) and s != "0" * 64 for s in frames),
                    f"Incomplete pixel evidence for {game} {mode}")
        for i in range(FRAMES):
            for mode in MODES[1:]:
                same(i + 1, f"{game}.{mode}.rgbaSha256",
                     routes["native"]["rgbaSha256"][i], routes[mode]["rgbaSha256"][i])
        require(record["matchedPixels"] is True and record["firstDifference"] is None,
                f"GPU did not confirm pixel parity for {game}")
        result["games"][game] = {key: record[key] for key in ("inputSha256", "limits", "peak", "final",
                                   "heldFrames", "adapter", "rejected", "completionChecks", "matchedPixels",
                                   "sceneChange")}
    # The summary alone cannot prove that the device and completion records exist.
    # Run only the repository's offline verifier, never a command from a report.
    verifier = Path(__file__).resolve().parents[1] / "inflight/run.py"
    checked = subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", verifier,
                              "verify", "--out", path.parent, "--pin", pin],
                             capture_output=True, timeout=120, encoding="utf-8", errors="replace")
    require(checked.returncode == 0 and digest(path) == pin,
            f"GPU evidence verification failed: {checked.stdout} {checked.stderr}")
    reply = json.loads(checked.stdout)
    require(reply["ok"] is True and reply["sha256"] == pin and reply["backend"] == "D3D12",
            "Unexpected GPU verification receipt")
    result["verifierSha256"] = digest(verifier)
    return result
