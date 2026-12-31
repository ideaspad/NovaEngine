"""Reproduce RFC-0022 design-review observations without changing a game or its active build.

This is a comparison, not an acceptance gate. A corrected implementation can
return different observations. Run only with the reviewed repository fixtures.
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "tools/qa_cli"), str(ROOT / "tests/library/build")]
import nova_session
import nova_trace
import test_import_graph as fixture
from test_v05 import MAIN, PREVIEW, CookError, build_project, inspect_project, prepare


def read(file):
    return json.loads(file.read_bytes())


def write(file, data):
    file.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


def change(source, old, new):
    if source.count(old) != 1:
        raise ValueError("review fixture changed: " + old)
    return source.replace(old, new)


def control_inputs():
    # Local validation only. No process is started and nothing is injected.
    result = {}
    for name, fields in (("key", {"kind": "press"}), ("pointer", {"kind": "capture"}),
                         ("positioned", {"kind": "capture", "x": 60, "y": 26})):
        row = dict(op="inject", session="test", seq=17, focus=1, code=1, **fields)
        try:
            nova_session.validate(dict(row, request=2))
            session = "accepted"
        except nova_session.Failure as failure:
            session = failure.diagnostic["reason"]
        # Trace has its own envelope. Check the same field set as Client._dispatch,
        # then the operation's own arguments. No live session is assumed.
        allowed = {"op", "session", "seq", *nova_trace.IDENTITY, *nova_trace.PARAMETERS["inject"]}
        if not row.keys() <= allowed:
            trace = "parameter_not_declared"
        else:
            try:
                nova_trace._arguments(row, None)
                trace = "accepted"
            except ValueError as error:
                trace = str(error)
        result[name] = dict(session=session, trace=trace)
    return result


def authoring(work, baseline):
    compiler = baseline / "compiler"
    source = (compiler / "example.tsx").read_text(encoding="utf-8")

    def invoke(*args):
        p = subprocess.run(["node", "compile.mjs", *args], cwd=compiler, capture_output=True, timeout=45)
        if p.returncode:
            problem = json.loads(p.stderr)
            if problem.get("error") not in {"unsafe_edit", "shared_site", "ambiguous_site", "binding"}:
                raise RuntimeError(problem)
            return problem
        return json.loads(p.stdout)

    def variant(name, text):
        folder = work / name
        folder.mkdir()
        entry = folder / "example.tsx"
        entry.write_text(text, encoding="utf-8")
        out = folder / "build"
        response = invoke("--trusted", entry, out)
        if "error" in response:
            return response
        files = ["main.json", "preview.json", "reward.json", "origins.json"]
        return dict(changed=[f for f in files if (baseline / "base" / f).read_bytes() != (out / f).read_bytes()])

    conditional = variant("conditional", change(
        source, "width={80}", 'width={read("canClaim") ? 80 : 120}'))
    if "error" not in conditional:
        conditional["bakedWidth"] = read(work / "conditional/build/reward.json")["button"]["width"]
    address = MAIN + "/2"
    literal = variant("literal", change(source, 'localId="2"', 'localId={"2"}'))
    if "error" not in literal:
        args = [work / "literal/example.tsx", work / "literal/build", address]
        literal["siteCount"] = invoke("--locate", *args)["identitiesAtSite"]
        result = invoke("--propose-drop-image", *args)
        literal["proposal"] = result.get("error", result.get("status"))
    return dict(conditional=conditional, literal=literal)


def decimal_default(work, baseline):
    folder = work / "precision"
    case = fixture.ImportGraph()
    case.root = prepare(baseline / "base", folder)
    case.tools = folder / "tools"
    prefab = case.add_halo()
    schema = case.read("types/halo.json")
    field = next(f for f in schema["types"][0]["fields"] if f["id"] == 2)
    field.update(default=0.1, range=[0, 0.1])
    case.write("types/halo.json", schema)
    values = prefab["nodes"][0]["components"][0]["fields"]
    values["2"] = field["default"]
    case.write(fixture.MAIN_PATH, prefab)
    plan = case.plan()
    public = next(f for f in plan["descriptions"]["types"][fixture.HALO]["fields"] if f["id"] == 2)
    out = folder / "build"

    def build():
        return build_project(case.root, out, target="windows", tools=case.tools)["contentRevision"]

    before = build()
    observed = dict(authoredDefault=field["default"], publicDefault=public["default"],
                    sourceRange=public.get("sourceRange"), publicRange=public["range"])
    values["2"] = public["default"]
    case.write(fixture.MAIN_PATH, prefab)
    try:
        observed["roundTrip"] = "same" if build() == before else "different"
    except CookError as exc:
        if exc.diagnostic.get("code") != "field_out_of_range":
            raise
        observed["roundTrip"] = exc.diagnostic["code"]
        observed["field"] = exc.diagnostic["field"]
    observed["activeUnchanged"] = read(out / "current.json")["contentRevision"] == before
    return observed


def independent_edits(work, baseline):
    # Two *sequential* builds of work copies from the same earlier version.
    # The shared directory below is private to this experiment.
    folder = work / "copies"
    original = prepare(baseline / "base", folder)
    a = shutil.copytree(original, folder / "a")
    b = shutil.copytree(original, folder / "b")
    out = folder / "build"

    def publish(project):
        receipt = build_project(project, out, target="windows", tools=folder / "tools")
        graph = inspect_project(out)["graph"]
        slices = {(e["source"], e["nodeLocalId"]): e["localId"]
                  for e in graph["edges"] if e["expectedType"] == "Texture"}
        return dict(revision=receipt["contentRevision"], attachment=slices.get((MAIN, "2")),
                    shared=slices[(PREVIEW, "1")])

    observations = {"base": publish(original)}
    shutil.copyfile(baseline / "right/main.json", a / fixture.MAIN_PATH)
    edit = read(b / fixture.PREVIEW_PATH)
    edit["nodes"][0]["image"]["localId"] = "8"
    write(b / fixture.PREVIEW_PATH, edit)
    observations["a"] = publish(a)
    try:
        observations["bFromBase"] = publish(b)
    except CookError as exc:
        if exc.diagnostic["code"] != "superseded":
            raise
        observations["bFromBase"] = dict(rejected="superseded")
    merged = shutil.copytree(a, folder / "merged")
    shutil.copyfile(b / fixture.PREVIEW_PATH, merged / fixture.PREVIEW_PATH)
    observations["bAppliedToA"] = publish(merged)
    return observations

def circuit(work):
    # Reuse the project model. The comparison deliberately has no drawing dependency.
    original = (ROOT / "samples/library/Circuit/Puzzle.cs").read_text(encoding="utf-8")
    moved = change(original, '"# @ $ . #"', '"# @ $.  #"')
    harness = """using Desktop;
using System.Text.Json;
var p = new Puzzle();
object State() => new { p.Steps, AtFive = p.Box(5, 3), p.Matched, p.Won };
if (!p.Move(1, 0) || !p.Move(1, 0)) throw new System.Exception("input");
var after = State();
if (!p.Undo()) throw new System.Exception("undo");
System.Console.WriteLine(JsonSerializer.Serialize(new { after, undo = State() }));
"""
    reports = {}
    for name, source in (("original", original), ("moved", moved)):
        project = work / "circuit" / name
        project.mkdir(parents=True)
        env = dict(os.environ, DOTNET_CLI_HOME=str(project / "home"), DOTNET_CLI_TELEMETRY_OPTOUT="1",
                   DOTNET_NOLOGO="1", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
                   DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="1", NUGET_PACKAGES=str(project / "packages"))
        example = ROOT / "tests/library/circuit/model/ModelTests.csproj"
        (project / "Puzzle.cs").write_text(source, encoding="utf-8")
        (project / "ModelTests.cs").write_text(harness, encoding="utf-8")
        (project / "NuGet.Config").write_text(
            "<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
        major = int(subprocess.check_output(["dotnet", "--version"], cwd=project, env=env, timeout=30).split(b".")[0])
        if major < 10:
            raise RuntimeError(".NET SDK 10 or newer required")
        # Retarget only the isolated comparison harness to the installed SDK.
        harness_project = change(example.read_text(encoding="utf-8"), "net10.0", f"net{major}.0")
        (project / example.name).write_text(harness_project, encoding="utf-8")
        subprocess.run(["dotnet", "build", example.name, "-c", "Release", "-o", "app", "--disable-build-servers"],
                       cwd=project, env=env, check=True, timeout=120, stdout=sys.stderr)
        reports[name] = json.loads(subprocess.check_output(
            ["dotnet", "app/ModelTests.dll"], cwd=project, env=env, timeout=30))
    return reports


def run(work):
    if work.is_relative_to(ROOT):
        raise ValueError("choose a fresh location outside the checkout")
    work.mkdir(parents=True, exist_ok=False)
    temp = work / "tmp"
    temp.mkdir()
    os.environ.update(TEMP=str(temp), TMP=str(temp), TMPDIR=str(temp), PYTHONDONTWRITEBYTECODE="1")
    baseline = work / "baseline"
    with (work / "baseline.log").open("wb") as log:
        subprocess.run([sys.executable, "-B", ROOT / "tools/authoring/verify.py", baseline],
                       cwd=ROOT, check=True, stdout=log, timeout=420)
    report = dict(versions=read(baseline / "result.json")["versions"], control=control_inputs(),
                  authoring=authoring(work, baseline),
                  precision=decimal_default(work, baseline), copies=independent_edits(work, baseline),
                  circuit=circuit(work))
    write(work / "observations.json", report)
    print(json.dumps(report, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("work", type=Path)
    run(parser.parse_args().work.resolve())
