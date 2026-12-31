"""Exercise generated project adapters and retain the evidence outside the checkout.

python -B tests/library/metadata/run_metadata.py --out F:/NovaRuns/LBTYPE-01/run-N

Use --generate-only for platform-independent declaration regressions. Full
execution uses the same Windows x64 toolchain as the isolated Runtime sample.
Artifact hashes identify this build. The public contract digest alone does not.
"""

import argparse
from copy import deepcopy
import importlib.util
import json
from pathlib import Path
import re
import shutil
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(ROOT / "tests/library/embed"))
from run_isolated import Run, digest, inventory, require, write_json


def load(path):
    spec = importlib.util.spec_from_file_location("library_metadata", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def snapshot(work):
    source = work / "source"
    paths = [ROOT / name for name in (
        "engine/reflection/public/nova/metadata.hpp", "engine/extension/public/nova/modules.hpp",
        "engine/bridges/registration/generate.py", "tools/binding_generator/library_metadata.py",
        "tests/library/embed/run_isolated.py")]
    paths.extend(p for p in sorted(HERE.glob("*")) if p.is_file())
    inputs = {p.relative_to(ROOT).as_posix(): digest(p) for p in paths}
    for path in inputs:
        (source / path).parent.mkdir(exist_ok=True, parents=True)
        shutil.copyfile(ROOT / path, source / path)
    require(inputs == inventory(source), "repository changed during snapshot")
    write_json(work / "inputs.json", inputs)
    return source, inputs


def regressions(module, source, work):
    project = module.read(source / "halo.json")
    history = module.read(source / "history.json")
    references = module.read(source / "references.json")
    original = [project, history, references]

    def render(data, dev=True):
        return module.generate(*data, "windows", dev, "halo.json")

    base = render(original)
    ship = render(original, False)
    for key, text in ship.items():
        if key != "manifest.json":
            require(base[key] == text, f"public {key} differs across profiles")
    require(json.loads(base["impact.json"]) == {"changes": []}, "unexpected baseline changes")
    require("submittedCount" not in "".join(ship.values()), "development field escaped into Shipping")
    require("submittedCount" in base["development.json"], "missing inspection field")
    data = deepcopy(original)
    current = data[0]["types"][0]["fields"]
    previous = data[1]["types"][0]["fields"]
    current[2].update(name="privateCounter", aliases=["oldCounter"], unit="privateUnit")
    previous[2].update(aliases=["debugAlias"])
    previous[1].update(permissions=["create", "read", "prefab", "update"])
    require("privateCounter" in render(data)["impact.json"], "development migration lost")
    require(render(data, False) == ship, "development-only changes affected shipping outputs")
    previous[1].update(permissions=["create", "read", "inspect"])
    previous[2].update(development=True)
    report = render(data, False)["impact.json"]
    change, = json.loads(report)["changes"]
    require(change["id"] == 2 and change["before"] == {"permissions": ["create", "read"]}
            and change["after"] == {"permissions": ["create", "prefab", "read", "update"]},
            f"shipping permission migration mismatch: {report}")
    current.pop()
    try:
        render(data, False)
    except ValueError as exc:
        require("must be retired" in str(exc), str(exc))
    else:
        raise RuntimeError("shipping skipped development retirement validation")
    data[0]["types"][0]["retired"].append(3)
    require(render(data, False)["impact.json"] == report, "retired development field in shipping report")
    failures = {}
    for label, message, mutate in [
        ("duplicate-number", "duplicate field id", lambda p, t, f, h, r: f[1].update(id=1)),
        ("duplicate-name", "duplicate field name", lambda p, t, f, h, r: f[1].update(name="texture")),
        ("alias-shadow", "duplicate field name", lambda p, t, f, h, r: f[1].update(aliases=["texture"])),
        ("reuse", "reused retired", lambda p, t, f, h, r: f[1].update(id=4)),
        ("reuse-after-drop", "reused historical", lambda p, t, f, h, r:
            (t.update(retired=[]), f[1].update(id=4))),
        ("drop-retired", "dropped retired", lambda p, t, f, h, r: t.update(retired=[])),
        ("missing-type", "missing type", lambda p, t, f, h, r: f[1].update(type="Unknown")),
        ("missing-capability", "missing Texture", lambda p, t, f, h, r: t.update(capabilities=[])),
        ("missing-binding", "setter", lambda p, t, f, h, r: t["methods"].pop(3)),
        ("wrong-parameter", "setter", lambda p, t, f, h, r: t["methods"][3]["parameters"].pop()),
        ("duplicate-method", "duplicate method id", lambda p, t, f, h, r: t["methods"][3].update(id=3)),
        ("unknown-provider", "missing provider", lambda p, t, f, h, r: t.update(provider="Ghost")),
        ("duplicate-type", "duplicate TypeGUID", lambda p, t, f, h, r: p["types"].append(deepcopy(t))),
        ("missing-module", "missing module", lambda p, t, f, h, r: p["definitions"][-1].update(public=["Ghost"])),
        ("removed-extension", "fx.json/nodes[0].component", lambda p, t, f, h, r: p.update(modules=[])),
        ("bad-unselected", "fx.json/nodes[0].component", lambda p, t, f, h, r:
            (p.update(modules=[]), t.update(fields=None, methods=None),
             p["types"].append({"guid": None, "provider": "Glow"}))),
        ("outside-range", "default outside", lambda p, t, f, h, r: f[1].update(default=1.5)),
        ("inverted", "inverted range", lambda p, t, f, h, r: f[1].update(range=[1, 0])),
        ("not-finite", "nonfinite", lambda p, t, f, h, r: f[1].update(default=float("inf"))),
        ("integer-as-bool", "required", lambda p, t, f, h, r: f[1].update(required=0)),
        ("id-as-bool", "invalid positive", lambda p, t, f, h, r: f[1].update(id=True)),
        ("lost-name", "explicit.json", lambda p, t, f, h, r: f[1].update(name="strength")),
        ("swapped-alias", "reassigned", lambda p, t, f, h, r:
            (f[1].update(name="strength"), f[0].update(aliases=["opacity"]))),
        ("lost-history-alias", "reassigned", lambda p, t, f, h, r:
            (h["fields"][1].update(aliases=["alpha"]), f[0].update(aliases=["alpha"]))),
        ("unretired-delete", "must be retired", lambda p, t, f, h, r: f.pop()),
        ("unknown-source-member", "fx.json", lambda p, t, f, h, r: r[0]["members"].append("ghost")),
        ("counter-input", "not configurable", lambda p, t, f, h, r: r[0]["members"].append("submittedCount")),
        ("counter-write", "inspect-only", lambda p, t, f, h, r: f[2]["permissions"].append("write")),
        ("private-layout", "unknown keys", lambda p, t, f, h, r: f[1].update(offset=8)),
        ("class-member", "reserved native", lambda p, t, f, h, r: f[0].update(name="Definition")),
        ("macro-field", "reserved native", lambda p, t, f, h, r: f[0].update(name="UINT32_MAX")),
        ("macro-method", "reserved native", lambda p, t, f, h, r: t["methods"][0].update(name="NULL")),
        ("atomic-min", "reserved native", lambda p, t, f, h, r: f[1].update(name="SIG_ATOMIC_MIN")),
        ("atomic-max", "reserved native", lambda p, t, f, h, r: f[2].update(name="SIG_ATOMIC_MAX")),
        ("errno", "reserved native", lambda p, t, f, h, r: t["methods"][0].update(name="errno")),
        ("shadow-token", "reserved native", lambda p, t, f, h, r: t["methods"][0].update(name="Token")),
        ("shadow-context", "reserved native", lambda p, t, f, h, r: t["methods"][0].update(name="Context")),
        ("dev-value", "inspection member", lambda p, t, f, h, r: f[2].update(name="value")),
        ("dev-dirty", "inspection member", lambda p, t, f, h, r: f[2].update(name="dirty")),
        ("dev-pending", "inspection member", lambda p, t, f, h, r: f[2].update(name="pendingOpacity")),
    ]:
        data = deepcopy(original)
        entity = data[0]["types"][0]
        mutate(data[0], entity, entity["fields"], data[1]["types"][0], data[2])
        try:
            render(data)
        except ValueError as exc:
            require(message in str(exc), f"{label}: {exc}")
            if label in ("removed-extension", "bad-unselected"):
                require("Halo a001002003004005, declared by ['Glow']" in str(exc), f"lost provider: {exc}")
            failures[label] = str(exc)
        else:
            raise RuntimeError(f"{label} was accepted")
        require(render(original) == base, f"failed to recover after {label}")

    data = deepcopy(original)
    entity = data[0]["types"][0]
    for values in (data[0]["definitions"], entity["fields"], entity["methods"],
                   data[1]["types"][0]["fields"], data[2]):
        values.reverse()
    for field in entity["fields"]:
        field["permissions"].reverse()
    require(render(data) == base, "scan order changes canonical artifacts")
    data = deepcopy(original)
    current = data[0]["types"][0]["fields"][1]
    previous = data[1]["types"][0]["fields"][1]
    current.update(default=0.1, range=[0.1, 1], aliases=["alpha", "strength"])
    previous.update(default=0.1, range=[0.1, 1], aliases=["strength", "alpha"],
                    permissions=list(reversed(current["permissions"])))
    require(not json.loads(render(data)["impact.json"])["changes"], "spurious change due to order or float32")
    current.update(name="strength", aliases=["opacity", "alpha"], unit="fraction", default=0.75)
    updated = render(data)
    change, = json.loads(updated["impact.json"])["changes"]
    require(set(change["changes"]) == {"name", "aliases", "unit", "default"}
            and change["omitted"] == ["fx.json/nodes[0].component"]
            and change["references"] == ["explicit.json/nodes[1].component"], f"incorrect migration {change}")
    changed_desc = json.loads(updated["description.json"])
    original_desc = json.loads(base["description.json"])
    require(changed_desc["signature"] != original_desc["signature"], "renamed SDK member not reported")
    write_json(work / "migration.json", change)
    data = deepcopy(original)
    data[0]["types"][0]["fields"][1].update(default=0.5)
    changed = render(data)
    require(json.loads(changed["description.json"])["signature"] == original_desc["signature"]
            and changed["description.json"] != base["description.json"], "semantic change was lost")
    data = deepcopy(original)
    data[0]["types"][0]["fields"][1]["permissions"].remove("write")
    denied = render(data)
    require(denied["description.json"] == base["description.json"]
            and denied["development.json"] != base["development.json"]
            and denied["game/halo_dev.cpp"] != base["game/halo_dev.cpp"], "grant not linked to generated code")
    data = deepcopy(original)
    data[0]["modules"] = []
    data[2] = []
    empty = render(data)
    require(not json.loads(empty["description.json"])["types"] and "game/halo.cpp" not in empty,
            "unselected provider escaped into empty target")

    for token, expected in (("1.0000000000000001", None), ("1e-400", None), ("-1e-400", None),
                            ("0.25000001490116119384765625000001", 0.2500000298023224)):
        path = work / "boundary.json"
        path.write_text((source / "halo.json").read_text(encoding="utf-8").replace(
            '"default": 1,', f'"default": {token},'), encoding="utf-8")
        try:
            actual = json.loads(render([module.read(path), history, references])["description.json"])
        except ValueError as exc:
            require(expected is None, str(exc))
            failures[token] = str(exc)
        else:
            require(expected is not None and actual["types"][0]["fields"][1]["default"] == expected,
                    "incorrect nearest-even rounding")
        require(render(original) == base, f"failed to recover after {token}")

    write_json(work / "rejected.json", failures)
    print(f"{len(failures)} rejected, subsequent generation recovered; order and migration verified", flush=True)
    return base, ship, failures



def output_regressions(module, source, work, dev, ship):
    from unittest.mock import patch
    baseline = module.read(source / "halo.json")
    output = work / "switch"
    module.publish(output, dev)
    saved = inventory(output)
    errors = {}
    for case in ("Registry", "Metadata", "Modules", "Runtime", "Frame", "Services", "Aux", "cOn", "Nul",
                 "LPT1", "com9", "Halo_dev", "HALO"):
        data = deepcopy(baseline)
        if case in ("Halo_dev", "HALO"):
            second = deepcopy(data["types"][0])
            second.update(guid="f000000000000003", name=case)
            data["types"].append(second)
        else:
            data["types"][0].update(name=case)
        try:
            module.generate(data, {"types": []}, [], "windows", True)
        except ValueError as exc:
            require(re.search(r"collision|device name|duplicate native type", str(exc)), str(exc))
            errors[case] = str(exc)
        else:
            raise RuntimeError(f"generated path collision accepted: {case}")
        module.publish(output, dev)
        require(saved == inventory(output), f"recovery changed the previous result after {case}")

    def reject(label):
        prior = inventory(output)
        try:
            module.publish(output, ship)
        except (ValueError, OSError) as exc:
            errors[label] = str(exc)
        else:
            raise RuntimeError(f"{label} must preserve the previous installation")
        require(inventory(output) == prior, f"partial installation after {label}")

    changed = output / "include/nova/halo.hpp"
    changed.write_bytes(b"edited elsewhere")
    reject("manual change")
    changed.write_bytes(dev["include/nova/halo.hpp"].encode("utf-8"))
    extra = output / "unrelated.json"
    extra.write_text("keep", encoding="utf-8")
    reject("unrelated")
    extra.unlink()
    manifest = output / "manifest.json"
    mode = manifest.stat().st_mode
    try:
        manifest.chmod(0o444)
        reject("read only")
    finally:
        manifest.chmod(mode)
    original_rename = Path.rename

    def fail_swap(self, target):
        if self.name == "candidate" and target == output:
            raise PermissionError("interrupted second rename")
        return original_rename(self, target)

    with patch.object(Path, "rename", fail_swap):
        reject("swap")
    require(inventory(output) == saved, "rollback failed")
    remove = shutil.rmtree

    def fail_retirement(path, *args, **kwargs):
        if Path(path).name.endswith("-previous"):
            raise PermissionError("injected after commit")
        return remove(path, *args, **kwargs)

    with patch.object(shutil, "rmtree", fail_retirement):
        module.publish(output, ship)
    require(any(inventory(old) == saved for old in work.glob(".switch-*-previous")), "backup not preserved")
    require(inventory(output) == {p: module.checksum(s) for p, s in ship.items()}, "development files remain")
    module.publish(output, dev)
    require(inventory(output) == saved, "development files not restored")
    write_json(work / "publishing.json", errors)
    print(f"{len(errors)} path, profile and publication failures recovered", flush=True)
    return errors


def build(run, source, work, inputs, profile, expected, module, modules):
    dev = profile == "dev"
    build_dir = work / profile
    sdk = work / (profile + "-sdk")
    options = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
               f"-DPython3_EXECUTABLE={sys.executable}", "-DNOVA_HALO_DEVELOPMENT=" + ("ON" if dev else "OFF")]
    if modules:
        options.append(f"-DNovaModules_DIR={modules}")
    run(profile + "-configure", "cmake", "-S", source, "-B", build_dir, *options)
    require(inventory(build_dir / "generated") == {k: module.checksum(v) for k, v in expected.items()},
            f"generation differs from staged {profile} inputs")
    run(profile + "-build", "cmake", "--build", build_dir, "--parallel", "5", "--verbose")
    ctest = run(profile + "-tests", "ctest", "--test-dir", build_dir, "--no-tests=error", "-V")
    require("100% tests passed" in ctest and ctest.count("field=2 rejected=1.5 accepted=0.25") == 3
            and all(re.search(rf"Test #[123]: {target} .*Passed", ctest) for target in ("halo_game", "halo_tool", "halo_example")),
            "not all three compiled consumers exercised V03")
    require(("inspection unauthorized=denied" in ctest) == dev, "inspection profile mismatch")
    run(profile + "-install", "cmake", "--install", build_dir, "--prefix", sdk)
    package = inventory(sdk)
    run(profile + "-overwrite", "cmake", "--install", build_dir, "--prefix", sdk,
        expected_error="NovaHalo installation already exists")
    require(inventory(sdk) == package, "overwrite changed a live SDK")
    require(package["share/NovaHalo/halo.json"] == module.checksum(expected["description.json"]),
            "installed description drift")
    require(package["share/NovaHalo/example.cpp"] == digest(source / "example.cpp"), "wrong SDK example")
    if dev:
        require(package["share/NovaHalo/halo_dev.json"] == module.checksum(expected["development.json"]),
                "wrong inspection description")
    symbols = run(profile + "-symbols", "dumpbin", "/symbols", sdk / "lib/nova_halo.lib")
    game_map = (build_dir / "halo_game.map").read_text(encoding="utf-8", errors="replace")
    tool_map = (build_dir / "halo_tool.map").read_text(encoding="utf-8", errors="replace")
    require("kHaloFactory" in game_map and "kHaloImporter" not in game_map
            and "kHaloImporter" in tool_map and "kHaloFactory" not in tool_map, "role registration drift")
    for marker in ("Inspect@halo@nova", "Write@halo@nova"):
        require((marker in symbols) == dev and (marker in game_map) == dev and marker not in tool_map,
                f"unexpected symbol {marker}")
    if not dev:
        markers = [b"halo_dev", b"submittedCount", b"kDevelopmentDigest", b"Inspect@halo", b"Write@halo"]
        for p in [*sorted(sdk.rglob("*")), build_dir / "halo_tool.exe", build_dir / "halo_game.exe",
                  build_dir / "halo_example.exe"]:
            if p.is_file():
                content = p.read_bytes()
                require(not any(marker in content for marker in markers), f"development payload in {p}")
        previous = inventory(work / "dev-sdk")
        run("prefix-conflict", "cmake", "--install", build_dir, "--prefix", work / "dev-sdk",
            expected_error="NovaHalo development installation found")
        require(previous == inventory(work / "dev-sdk"), "modified existing development installation")
    binaries = {file: digest(build_dir / file) for file in ("halo_game.exe", "halo_example.exe", "halo_tool.exe",
                                                           "halo_game.map", "halo_tool.map", "halo_example.map")}
    identity = {"inputs": inputs, "platform": "windows-x64", "profile": profile,
                "manifest": json.loads(expected["manifest.json"]), "package": package, "binaries": binaries}
    build_id = module.checksum(module.canonical(identity))
    write_json(work / (profile + "-build-id.json"), {"buildId": build_id, **identity})
    return {"buildId": build_id, "package": package, "binaries": binaries,
            "native": next(line for line in ctest.splitlines() if "native calls=" in line)}


def missing_implementation(run, source, work):
    # Only a private copy is changed. Remove the definition while retaining
    # its declaration and the generated typed factory. Exercise the real linker.
    isolated = work / "missing-source"
    shutil.copytree(work / "source", isolated)
    data = isolated / "tests/library/metadata"
    path = data / "halo_impl.cpp"
    original = path.read_text(encoding="utf-8")
    require(original.count("Result SetOpacity(") == 1, "cannot isolate SetOpacity")
    path.write_text(original.replace("Result SetOpacity(", "Result MissingSetter("), encoding="utf-8")
    build_dir = work / "missing-build"
    run("missing-configure", "cmake", "-S", data, "-B", build_dir, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
        f"-DPython3_EXECUTABLE={sys.executable}", "-DNOVA_HALO_DEVELOPMENT=OFF")
    output = run("missing-link", "cmake", "--build", build_dir, "--target", "halo_example",
                 expected_error="SetOpacity")
    require(re.search(r"LNK20(?:01|19)", output) and not (build_dir / "halo_example.exe").exists(),
            "missing setter did not fail at the link boundary")
    shutil.copyfile(source / "halo_impl.cpp", path)
    run("restored-link", "cmake", "--build", build_dir, "--target", "halo_example")
    recovered = run("restored-run", build_dir / "halo_example.exe")
    require("field=2 rejected=1.5 accepted=0.25" in recovered, "failed to recover after missing setter")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--generate-only", action="store_true")
    parser.add_argument("--modules", type=Path, help="Optional directory containing NovaModulesConfig.cmake")
    parser.add_argument("--vs-root", type=Path, help="Absolute VS 2022 installation path if absent from vswhere")
    args = parser.parse_args()
    work = args.out.resolve()
    require(args.out.is_absolute() and not work.is_relative_to(ROOT), "use a new absolute path outside the checkout")
    work.mkdir(parents=True, exist_ok=False)
    staged, inputs = snapshot(work)
    source = staged / "tests/library/metadata"
    module = load(staged / "tools/binding_generator/library_metadata.py")
    dev, ship, failures = regressions(module, source, work)
    publishing = output_regressions(module, source, work, dev, ship)
    evidence = {"inputs": inputs, "public": module.checksum(dev["description.json"]),
                "development": module.checksum(dev["development.json"]),
                "rejected": len(failures), "publishing": len(publishing), "builds": {}}
    if not args.generate_only:
        run = Run(work, vs_root=args.vs_root)
        modules = args.modules.resolve() if args.modules else None
        if modules:
            evidence["modulePackage"] = inventory(modules)
        for profile, files in (("dev", dev), ("ship", ship)):
            evidence["builds"][profile] = build(run, source, work, inputs, profile, files, module, modules)
        missing_implementation(run, source, work)
    require(inputs == inventory(staged), "staged source changed")
    require(inputs == {p: digest(ROOT / p) for p in inputs}, "repository inputs changed during this run")
    write_json(work / "summary.json", evidence)
    print("PASS summary", digest(work / "summary.json"), flush=True)


if __name__ == "__main__":
    main()
