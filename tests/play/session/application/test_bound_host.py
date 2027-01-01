"""Offline CLI binding and editing. Nothing in the fixture is an executable application."""
from copy import deepcopy
from base64 import b64encode
from hashlib import sha256
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from zipfile import ZipFile


ROOT = Path(__file__).resolve().parents[4]
ENTRY = ROOT / "tools/qa_cli/nova_agent.py"
SOURCE = runpy.run_path(str(ROOT / "tests/play/edit/commands/run.py"))
FIELD = dict(SOURCE["ADDRESS"], placements=["10"])
POINT = dict(viewport="main", frame=1, submission=1, point=[16, 24])
EDIT = dict(op="set", selection=POINT, address=FIELD, scope="source",
            expected=dict(effective=24, overrideExists=False), value=48)
VERSIONS = ("sdkId", "buildId", "contentRevision", "sourceRevision")
PY = [sys.executable, "-I", "-B", "-S", "-X", "utf8"]


def save(path, value):
    data = value if type(value) is bytes else json.dumps(value, ensure_ascii=False).encode()
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    return sha256(data).hexdigest()


def inventory(root):
    return {p.relative_to(root).as_posix(): sha256(p.read_bytes()).hexdigest()
            for p in sorted(root.rglob("*")) if p.is_file()}


def install_fixture(root):
    """Arrange a private test SDK from this checkout without publishing a distribution."""
    installer = ENTRY.with_name("install_agent.py")
    layout = runpy.run_path(str(installer))
    overrides = {layout["ENTRY"]: installer, "README.md": Path(__file__).with_name("README.md")}
    for name in layout["FILES"]:
        file = root / name
        file.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(overrides.get(name, ROOT / name), file)
    receipt = dict(schema=layout["SCHEMA"], files=inventory(root), authoringPin="3" * 64, editPin="6" * 64)
    return save(root / layout["MANIFEST"], layout["_canonical"](receipt))


def issue(root, version="A"):
    """Sign a fixture once with an ephemeral system provider. Never store the private key."""
    files = SOURCE["project"](root / "project")
    (root / "project/Art").rename(root / "project/Assets")
    config = json.loads(files["nova.project.json"])
    save(root / "project/nova.project.json", dict(config, assetRoots=["Assets"]))
    slots = [f"{i:02}.png" for i in range(16)]
    for name in slots:
        save(root / "art" / name, name.encode())
    clients = {f"{name}.dll": save(root / f"{name}.dll", name.encode()) for name in (
        "Nova.Language", "Nova.Assets", "Nova.Scene", "Nova.SceneAssets",
        "Game.Types", "Game.Factory", "SceneClient")}
    for name in ("Nova.Ui.dll", "Nova.Effects.dll", "Nova.Composition.dll", "Nova.Desktop.dll"):
        save(root / name, name.encode())
    clients.update({"SceneClient.runtimeconfig.json": "1" * 64, "SceneClient.deps.json": "2" * 64})
    code = {"Marker.cs": save(root / "project/Types/Marker.cs", b"// fixture")}
    source = save(root / "authoring.json", dict(schema="nova.scene.client.v1", profile="preview",
                  namespace="grid", digest=config["declarations"]["sha256"], installPin="3" * 64,
                  buildPin="4" * 64, files=dict(client=clients, code=code)))
    save(root / "application.json", dict(profile="preview", project="grid", content="project",
                                        art="art", authoringPin=source, slots=slots, sdkId="5" * 64))
    baseline = dict(application="grid", profile="preview", target="win-x64", runtime="10.0.16",
                    backend="CoreCLR", sdk="5" * 64, files=inventory(root))
    module = save(root / "business/Game.Business.dll", b"business")
    command = """
$ErrorActionPreference = 'Stop'
$signer = [System.Security.Cryptography.ECDsa]::Create([System.Security.Cryptography.ECCurve+NamedCurves]::nistP256)
try {
    $inputObject = [Console]::In.ReadToEnd() | ConvertFrom-Json -AsHashtable
    $baseline = $inputObject.baseline
    $baseline.trust = [Convert]::ToBase64String($signer.ExportSubjectPublicKeyInfo())
    $body = [Text.Encoding]::UTF8.GetBytes(($baseline | ConvertTo-Json -Compress -Depth 8))
    $pin = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($body)).ToLowerInvariant()
    $doc = [ordered]@{schema='nova.business.v1';version=$inputObject.version;entry='Project.Game';
        moduleSha256=$inputObject.module;baselineSha256=$pin;baseline=$baseline}
    $raw = [Text.Encoding]::UTF8.GetBytes(($doc | ConvertTo-Json -Compress -Depth 8))
    $signature = $signer.SignData($raw,[Security.Cryptography.HashAlgorithmName]::SHA256)
    [IO.File]::WriteAllBytes('manifest.json',$raw)
    [IO.File]::WriteAllBytes('manifest.sig',$signature)
} finally {
    $signer.Dispose()
}
"""
    subprocess.run(["pwsh", "-NoProfile", "-NonInteractive", "-Command", command],
                   cwd=root / "business", input=json.dumps(dict(baseline=baseline, module=module, version=version)).encode(),
                   timeout=30, check=True, capture_output=True)
    return sha256((root / "business/manifest.json").read_bytes()).hexdigest()


def recording(index):
    """An artificial single-frame coverage map, deliberately without any business command."""
    identity = dict(session="a" * 32, buildId=index["buildId"], generation=1, mountGeneration=1,
                    contentRevision=index["contentRevision"], runtimeId=123)
    start = dict(ok=True, host=index["desktop"]["host"], discovery={k: index[k] for k in VERSIONS},
                 application=index["desktop"]["application"], version=index["desktop"]["version"], profile="preview",
                 identity=identity, session=identity["session"], pid=123, logicalWidth=100, logicalHeight=80,
                 width=100, height=80, divisor=1, phaseX=0, phaseY=0)
    source = dict(address=FIELD, layers=[dict(layer="default", value=6), dict(layer="field", value=24)],
                  runtime=24, dynamic=False, runtimeOverride=False)
    target = dict(id="marker", generation=1, x=10, y=20, width=40, height=20, action="tap", source=source)
    observation = dict(world=1, load=1, state=dict(revision=index["contentRevision"]), targets=[target])
    receipt = dict(frame=1, device=2, epoch=3, completion=1, submitted=1, presented=1, readback=1, records=1)
    frame = dict(number=1, frame=1, ok=True, session=identity["session"], clock=0, elapsed=0, cancelCount=0,
                 latestSeq=0, history=[], receipt=receipt, gpu=receipt, rows=[0] * 10,
                 contentRevision=index["contentRevision"], imagePins=index["desktop"]["host"]["imagePins"],
                 observation=observation)
    return dict(start=start, frames=[frame], queries=[], facts=[])


@unittest.skipUnless(os.name == "nt" and shutil.which("pwsh"), "requires Windows and PowerShell 7")
class Binding(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temporary = TemporaryDirectory(prefix="Nova 签名 ")
        cls.addClassCleanup(temporary.cleanup)
        cls.path = Path(temporary.name).resolve()
        if cls.path.is_relative_to(ROOT):
            raise ValueError("use a local temporary directory outside the checkout")
        cls.base = cls.path / "original"
        cls.pin = issue(cls.base)

    def setUp(self):
        temporary = TemporaryDirectory(dir=self.path)
        self.addCleanup(temporary.cleanup)
        self.home = Path(temporary.name)
        self.app = shutil.copytree(self.base, self.home / "app")
        self.project = self.app / "project"
        self.index = self.cli()

    def cli(self, command="discover", extra=(), *, pinned=True, code=0, error=None, request=None):
        args = [*PY, ENTRY, command, "--project", self.project, *extra]
        if pinned:
            args.extend(["--manifest-pin", self.pin])
        if request is not None:
            save(self.home / "request.json", request)
            args.extend(["--request", self.home / "request.json"])
        process = subprocess.run(args, cwd=self.home, timeout=30, capture_output=True)
        self.assertEqual(process.stderr, b"")
        self.assertEqual(process.returncode, 2 if error else code, process.stdout)
        response = json.loads(process.stdout)
        if error:
            self.assertEqual(response["error"]["code"], error, response)
        return response

    def clip(self):
        if not self.index["sourceRevision"]:
            self.skipTest("capture requires local NTFS file identity and USN")
        self.data = recording(self.index)
        return self.write_clip()

    def write_clip(self):
        filename = self.home / "clip.json"
        return ["--capture", filename, "--capture-pin", save(filename, self.data)]

    def test_installation_anchor_and_signature(self):
        self.assertFalse(self.index["hostBound"])
        self.assertTrue(self.index["desktop"]["manifestPinned"])
        self.assertEqual(self.index["buildId"], self.pin)
        self.assertEqual(self.index["sdkId"], "5" * 64)
        self.assertFalse(self.cli(pinned=False)["desktop"]["manifestPinned"])
        self.cli(extra=["--manifest-pin", "a" * 64], pinned=False, error="pin_mismatch")
        sig = self.app / "business/manifest.sig"
        previous = sig.read_bytes()
        sig.write_bytes(bytes(64))
        self.cli(error="manifest_signature")
        sig.write_bytes(previous)
        self.assertEqual(self.cli(), self.index)

    def test_no_unsigned_or_cross_build_sibling(self):
        for name, reason in [("application.json", "desktop_file_mismatch"),
                             ("Nova.Desktop.dll", "desktop_file_mismatch"),
                             ("Nova.Language.dll", "desktop_file_mismatch"),
                             ("project/Types/Marker.cs", "desktop_file_mismatch"),
                             ("authoring.json", "desktop_file_mismatch"),
                             ("business/Game.Business.dll", "module_mismatch")]:
            path = self.app / name
            before = path.read_bytes()
            path.write_bytes(before + b" ")
            self.cli(error=reason)
            path.write_bytes(before)
        folder = self.app / (".nova-edit-" + "7" * 64)
        save(folder / "intent.json", {})
        self.assertEqual(self.cli()["buildId"], self.pin)
        save(folder / "other.dll", b"not permitted")
        self.cli(error="invalid_edit_log")

    def test_empty_invalid_edit_directories_are_rejected_like_cold_start(self):
        for name in (".nova-edit-invalid", ".NOVA-EDIT-" + "7" * 64, ".nova-edit-" + "C" * 64):
            folder = self.app / name
            folder.mkdir()
            self.cli(error="invalid_edit_log")
            folder.rmdir()

    def test_signed_nonbaseline_is_not_a_bundled_installation(self):
        foreign = self.home / "elsewhere"
        self.pin = issue(foreign, version="Later")
        self.project = foreign / "project"
        self.cli(error="baseline_version")

    def test_current_image_and_project_version(self):
        options = self.clip()
        self.assertTrue(self.cli(extra=options)["hostBound"])
        self.assertFalse(self.cli(extra=options, pinned=False)["hostBound"])
        image = self.app / "art/01.png"
        data = image.read_bytes()
        image.write_bytes(b"replacement")
        self.cli(extra=options, error="host_mismatch")
        image.write_bytes(data)
        scene = self.project / "Assets/board.json"
        scene.write_bytes(scene.read_bytes())
        self.assertNotEqual(self.cli()["sourceRevision"], self.index["sourceRevision"])
        self.cli(extra=options, error="version_mismatch")

    def test_observation_cannot_move_or_substitute_the_entry(self):
        observed = self.cli(extra=self.clip())["observation"]
        file = self.home / "obs.json"
        for field, value in [("assembly", "SceneClient.dll"), ("sha256", "2" * 64),
                             ("moduleSha256", "a" * 64), ("manifestSha256", "b" * 64),
                             ("baselineSha256", "c" * 64)]:
            item = deepcopy(observed)
            item["host"][field] = value
            save(file, item)
            self.cli(extra=["--observation", file], error="host_mismatch")
        save(file, observed)
        self.project = shutil.copytree(self.base, self.home / "other") / "project"
        self.cli(extra=["--observation", file], error="version_mismatch")

    def test_no_split_trace_and_no_auto_replay(self):
        options = self.clip()
        query = dict(command="tap", viewport="main", seq=1)
        before = inventory(self.app)
        for extra, pin, reason in [(options, False, "manifest_pin_required"),
                                   (options[:2], True, "capture_pin_required"),
                                   (options, True, "unseen_command")]:
            row = self.cli("trace", extra, pinned=pin, code=3, request=query)
            self.assertFalse(row["replay"])
            self.assertEqual((row["status"], row["reason"]), ("insufficient", reason))
        save(self.home / "obs.json", self.cli(extra=options)["observation"])
        save(self.home / "events.json", {"rows": []})
        result = self.cli("trace", ["--observation", self.home / "obs.json", "--events", self.home / "events.json"],
                          request=query, code=3)
        self.assertEqual(result["reason"], "capture_required")
        self.data["frames"][0]["session"] = "b" * 32
        gap = self.cli("trace", self.write_clip(), request=query, code=3)
        self.assertTrue(gap["hostBound"])
        self.assertFalse(gap["replay"])
        self.assertEqual((gap["status"], gap["reason"]), ("insufficient", "unrelated_step"))
        self.assertEqual(inventory(self.app), before)

    def test_only_external_witness_can_confirm_a_business_fact(self):
        self.clip()
        sample = runpy.run_path(str(ROOT / "tests/play/session/frames/test_frames.py"))
        query = sample["QUERY"]
        frames = sample["frames"]
        namespace = self.index["desktop"]
        host = namespace["host"]
        versions = {k: self.index[k] for k in VERSIONS}
        source = self.data["frames"][0]["observation"]["targets"][0]["source"]

        def synthetic(rejected=False):
            _, clip, _ = sample["sample"](rejected=rejected)
            start = clip["start"]
            start.update(host=host, application=namespace["application"], discovery=versions)
            start["identity"].update({k: versions[k] for k in ("buildId", "contentRevision")})
            for frame in clip["frames"]:
                frame.update(imagePins=host["imagePins"], contentRevision=versions["contentRevision"])
                view = frame["observation"]
                view["state"]["revision"] = versions["contentRevision"]
                for target in view["targets"]:
                    target["source"] = deepcopy(source)
                for row in frame["history"]:
                    row.update(start["identity"])
                    if row["phase"] == "done":
                        row["state"] = deepcopy(view)
                        row["receipt"].update(build=versions["buildId"], revision=versions["contentRevision"],
                                              applicationBuild=host["moduleSha256"])
            return clip

        # Only the reference recorder issues a witness. Each candidate below
        # gets its own new capture digest, never a new independent witness.
        original = synthetic()
        witness = frames.witness_digest(original["start"], original["frames"], original["facts"][0])
        proof = ["--witness-pin", witness]
        self.data = deepcopy(original)
        options = self.write_clip()
        confirmed = self.cli("trace", [*options, *proof], request=query)
        self.assertEqual((confirmed["status"], confirmed["witnessPin"]), ("occurred", witness))
        self.assertNotEqual(confirmed["witnessSha256"], witness)
        self.cli("trace", [*options, *proof, *proof], request=query, error="invalid_arguments")
        self.cli("trace", [*options, "--witness-pin", "bad"], request=query, error="invalid_arguments")
        self.cli(extra=[*options, *proof], error="invalid_arguments")
        self.cli("trace", options, request=dict(query, witnessPin=witness), error="invalid_trace_request")
        self.data["witnessPin"] = witness
        missing = self.cli("trace", self.write_clip(), request=query, code=3)
        self.assertEqual((missing["witnessPin"], missing["reason"]), (None, "witness_pin_required"))
        self.data = deepcopy(original)
        altered = b'{"enabled":0}'
        self.data["facts"][0].update(document64=b64encode(altered).decode(), sha256=sha256(altered).hexdigest())
        substituted = self.cli("trace", [*self.write_clip(), *proof], request=query, code=3)
        self.assertEqual(substituted["reason"], "witness_mismatch")
        self.assertFalse(substituted["replay"])
        self.data = synthetic(rejected=True)
        denied = self.cli("trace", self.write_clip(), request=query)
        self.assertEqual((denied["status"], denied["reason"], denied["witnessPin"]),
                         ("not_occurred", "game_rejected", None))

    def test_permission_and_exact_approved_source_change(self):
        observation = self.cli(extra=self.clip())["observation"]
        filename = self.home / "obs.json"
        grant = self.home / "grant.json"
        consent = dict(schema="nova.agent.grant.v1", actor="tester", project=str(self.project),
                       observationPin=save(filename, observation), permissions=["editSource"],
                       address=FIELD, scope="source")
        options = ["--observation", filename, "--grant", grant, "--grant-pin", save(grant, consent)]
        self.cli("plan", options, request=EDIT, pinned=False, error="manifest_pin_required")
        proposal = self.cli("plan", options, request=EDIT)
        operation = proposal["plan"]["digest"]
        result = self.cli("commit", [*options, "--approve", operation], request=EDIT)
        self.assertEqual(result["receipt"]["state"], "committed")
        self.assertEqual(result["readback"]["effective"], 48)
        current = self.cli()
        self.assertEqual(current["desktop"]["host"], self.index["desktop"]["host"])
        self.assertNotEqual(current["contentRevision"], self.index["contentRevision"])
        self.cli("commit", [*options, "--approve", operation], request=EDIT, error="already_submitted")
        self.cli("plan", options, request=EDIT, error="stale")

    def test_relocated_historical_review_never_confers_live_identity(self):
        self.clip()
        cli = self.home / "Agent"
        issuer = install_fixture(cli)
        archive = self.home / "Archive"
        folder = archive / "absent"
        capture = save(folder / "capture.json", self.data)
        request = save(folder / "request.json", dict(command="tap", seq=1, viewport="main"))
        trace = [*PY, cli / "nova_agent.py", "--install-pin", issuer, "trace",
                 "--project", self.project, "--manifest-pin", self.pin, "--capture", folder / "capture.json",
                 "--capture-pin", capture, "--request", folder / "request.json"]
        result = subprocess.run(trace, cwd=self.home, capture_output=True, timeout=30)
        self.assertEqual(result.returncode, 3, (result.stdout, result.stderr))
        response = json.loads(result.stdout)
        self.assertEqual(response["reason"], "unseen_command")
        row = dict(seq=1, command="tap", status="insufficient", reason=response["reason"], capturePin=capture,
                   requestPin=request, responsePin=save(folder / "response.json", result.stdout),
                   session=self.data["start"]["session"], witnessPin=None, witnessSha256=None, request=None)
        report = dict(schema="nova.play.trace-a.v1", ok=True, sdkId=self.index["sdkId"], installPin=issuer,
                      queries=dict(absent=row), manifests=dict(Grid=self.pin),
                      sessions=dict(example=dict(session=row["session"], pid=self.data["start"]["pid"])),
                      results=dict(occurred=0, not_occurred=0, insufficient=1))
        target = shutil.copytree(self.app, self.home / "Elsewhere")
        self.project = target / "project"
        self.cli(extra=self.write_clip(), error="version_mismatch")
        check = [*PY, Path(__file__).with_name("review.py"), "--agent", cli, "--install-pin", issuer,
                 "--app", target, "--run", archive, "--pin", save(archive / "report.json", report)]
        before = inventory(self.home)
        reviewed = subprocess.run(check, cwd=self.home, capture_output=True, timeout=30, check=True)
        self.assertEqual(before, inventory(self.home))
        verdict = json.loads(reviewed.stdout)
        self.assertTrue(verdict["archived"])
        self.assertEqual(verdict["results"], report["results"])
        for flag in ("hostBound", "captureEligible", "replay"):
            self.assertFalse(verdict[flag])
        save(folder / "unrelated.txt", b"not part of the published record")
        bundle = [*PY, Path(__file__).with_name("bundle.py"), *check[len(PY) + 1:], "--out"]
        archives = []
        for name in ("one.zip", "two.zip"):
            filename = self.home / name
            packed = subprocess.run([*bundle, filename], cwd=self.home, capture_output=True, timeout=30, check=True)
            self.assertEqual(json.loads(packed.stdout)["sha256"], sha256(filename.read_bytes()).hexdigest())
            archives.append(filename.read_bytes())
            with ZipFile(filename) as received:
                self.assertEqual(set(received.namelist()), {"TraceReview/" + file for file in (
                    "README.md", "review.json", "review.py", "run/report.json", "run/absent/capture.json",
                    "run/absent/request.json", "run/absent/response.json")})
                self.assertEqual(received.read("TraceReview/review.json"), reviewed.stdout)
        self.assertEqual(*archives)
        for name, reason in ((self.home / "one.zip", "new_zip_required"),
                             (archive / "nested.zip", "external_output_required")):
            refusal = subprocess.run([*bundle, name], cwd=self.home, capture_output=True, timeout=30)
            self.assertEqual(refusal.returncode, 2)
            self.assertEqual(json.loads(refusal.stdout)["reason"], reason)
        report["sessions"]["example"]["pid"] += 1
        check[-1] = save(archive / "report.json", report)
        changed = subprocess.run(check, cwd=self.home, capture_output=True, timeout=30)
        self.assertEqual(changed.returncode, 2)
        self.assertEqual(json.loads(changed.stdout)["reason"], "wrong_session")
        report["sessions"]["example"]["pid"] -= 1
        row.pop("witnessPin")
        check[-1] = save(archive / "report.json", report)
        missing = subprocess.run(check, cwd=self.home, capture_output=True, timeout=30)
        self.assertEqual(missing.returncode, 2)
        self.assertEqual(json.loads(missing.stdout)["reason"], "missing_witness_input")
        row["witnessPin"] = None
        # A faulty producer can hash a reply with an extra, unsupported result.
        # Independently recomputing the entire response must still catch it.
        row["responsePin"] = save(folder / "response.json", dict(response, business=dict(effect="occurred")))
        check[-1] = save(archive / "report.json", report)
        refused = subprocess.run(check, cwd=self.home, capture_output=True, timeout=30)
        self.assertEqual(refused.returncode, 2)
        self.assertEqual(json.loads(refused.stdout)["reason"], "changed_verdict:absent")
