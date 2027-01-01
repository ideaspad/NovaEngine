"""PLTRACE-01/02. Exercise the public CLI in fresh local processes.

Only the source project is real in this suite. The tiny CPU observation
below is deliberate input data. It cannot verify presentation or gameplay.
"""
import argparse
from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest


ROOT = Path(__file__).resolve().parents[4]
TOOLS = ROOT / "tools" / "qa_cli"
sys.path.insert(0, str(TOOLS))
import nova_agent
from agent_protocol import MAX_REQUEST, VERSIONS
import agent_project

DATA = runpy.run_path(str(ROOT / "tests/play/edit/commands/run.py"))
ADDRESS = dict(DATA["ADDRESS"], placements=["10"])
POINT = dict(viewport="main", frame=7, submission=8, point=[16, 24])
EDIT = dict(op="set", selection=POINT, address=ADDRESS, scope="source",
            expected=dict(effective=24, overrideExists=False), value=48)


def save(path, value):
    raw = value if type(value) is bytes else json.dumps(value, ensure_ascii=False, allow_nan=False).encode()
    path.write_bytes(raw)
    return sha256(raw).hexdigest()


def isolate(root):
    """Exercise only the production imports outside the checkout and test data."""
    import edit_sdk

    files = {name: source for name, source in edit_sdk.SOURCES.items() if name.startswith("tools/")}
    for module in ("nova_agent", "agent_protocol", "agent_project", "agent_pick", "agent_edit",
                   "agent_outcome", "inspect_impact", "nova_observe", "observe_request"):
        name = f"tools/qa_cli/{module}.py"
        files[name] = name
    for name, source in files.items():
        target = root / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(ROOT / source, target)
    return root / "tools/qa_cli/nova_agent.py"


def capture(index, *, value=24, frame=7):
    """Synthetic source observations of the generic S2 marker."""
    layers = [dict(layer="default", value=6), dict(layer="field", value=24)]
    if value != 24:
        layers.append(dict(layer="placement", value=value))
    item = dict(id="marker", world="board", load="first", object="token", objectGeneration=5,
                alive=True, address=ADDRESS, layers=layers, runtime=value, runtimeOverride=False, dynamic=False)
    draw = dict(instance=item["id"], objectGeneration=item["objectGeneration"], rect=[0, 0, 20, 10],
                transform=[2, 0, 0, 2, 10, 20], clips=[[10, 20, 35, 18]], input="target", opacity=1)
    shown = dict(viewport="main", frame=frame, submission=frame + 1, submitted=True, presented=True,
                 bounds=[0, 0, 100, 80], draws=[draw])
    return dict(schema="nova.session.v1", **{k: index[k] for k in VERSIONS}, session="a" * 32,
                runtimeId=7, generation=1, mountGeneration=2,
                host=dict(kind="managed", assembly="Example.dll", sha256="e" * 64, presentation="cpu"),
                instancesComplete=True, instances=[item], frames=[shown])


class AgentCLI(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory(dir=self.work, prefix="会话 ")
        self.addCleanup(directory.cleanup)
        self.folder = Path(directory.name).resolve()
        self.root = self.folder / "源工程"
        self.initial = DATA["project"](self.root)
        self.index = self.invoke("discover")
        self.assertIsNotNone(self.index["sourceRevision"], "use a local NTFS volume with USN")
        self.obs = self.folder / "已展示.json"
        self.grant = self.folder / "授权.json"
        self.point()

    def point(self, observation=None):
        self.observation = capture(self.index) if observation is None else observation
        self.pin = save(self.obs, self.observation)

    def authorize(self, **changes):
        grant = dict(schema="nova.agent.grant.v1", actor="reviewer", project=str(self.root),
                     observationPin=self.pin, address=ADDRESS, scope="source", permissions=["editSource"])
        self.approval = save(self.grant, grant | changes)
        self.rights = ("--grant", self.grant, "--grant-pin", self.approval)

    def files(self):
        return {p.relative_to(self.root).as_posix(): p.read_bytes()
                for p in self.root.rglob("*") if p.is_file()}

    def invoke(self, command, request=None, *options, observed=False, refusal=False, error=None):
        original = self.files()
        previous = {f.name for f in self.folder.glob(".nova-edit-*")}
        args = [sys.executable, "-I", "-B", "-S", "-X", "utf8", self.entry, *self.launch,
                command, "--project", self.root, *options]
        if request is not None:
            path = self.folder / "输入.json"
            save(path, request)
            args += ["--request", path]
        if observed:
            args += ["--observation", self.obs]
        result = subprocess.run(args, cwd=self.folder, capture_output=True, timeout=45)
        self.assertEqual(result.stderr, b"", result.stderr.decode(errors="replace"))
        actual = json.loads(result.stdout)
        self.assertEqual(result.returncode, 2 if error else 3 if refusal else 0, actual)
        self.assertIs(actual["ok"], not (error or refusal), actual)
        if error:
            self.assertEqual(actual["error"]["code"], error, actual)
        if command != "commit" or error:
            self.assertEqual(self.files(), original)
            self.assertEqual({f.name for f in self.folder.glob(".nova-edit-*")}, previous)
        return actual

    def test_discovery_and_viewport_use_the_same_revision(self):
        self.assertEqual(self.index["mode"], "offline")
        self.assertFalse(self.index["capabilities"]["select"])
        no_frame = dict(self.observation, frames=[])
        self.point(no_frame)
        headless = self.invoke("discover", observed=True)
        self.assertEqual(headless["mode"], "headless")
        self.assertFalse(headless["capabilities"]["screen"])
        rejected = self.invoke("select", POINT, observed=True, refusal=True)
        self.assertIn("unpresented", rejected["reasons"])
        self.point()
        live = self.invoke("discover", observed=True)
        self.assertEqual(live["mode"], "presented")
        self.assertFalse(live["hostBound"])
        self.assertEqual(live["types"], self.index["types"])
        self.assertFalse(any(live["permissions"][k] for k in ("writeSource", "drive", "publish", "build")))
        pick = self.invoke("select", POINT, "--observation-pin", self.pin, observed=True)
        ui = nova_agent.select(agent_project.snapshot(self.root), self.observation, POINT)
        self.assertTrue(pick["observationPinned"])
        self.assertEqual(pick["observationPin"], self.pin)
        self.assertEqual({k: pick[k] for k in ui}, ui)
        self.assertEqual(pick["hitStack"][0]["local"], [3, 2])
        self.assertEqual(pick["address"], ADDRESS)
        self.assertFalse(pick["writesAuthorized"])
        details = self.invoke("inspect", dict(address=ADDRESS))
        for key in ("source", "layers", "declaration"):
            self.assertEqual(pick[key], details[key])
        self.assertEqual([v["value"] for v in pick["layers"]], [6, 24])
        self.assertEqual(details["source"]["references"]["inRoot"], 2)

    def test_stale_occluded_or_shared_never_guess(self):
        old = self.invoke("select", dict(POINT, frame=6), observed=True, refusal=True)
        self.assertIn("stale_frame", old["reasons"])
        shielded = deepcopy(self.observation)
        draws = shielded["frames"][0]["draws"]
        draws.append(dict(draws[0], instance=None, input="block"))
        self.point(shielded)
        stopped = self.invoke("select", POINT, observed=True, refusal=True)
        self.assertIn("blocked", stopped["reasons"])
        self.assertTrue(stopped["candidates"])
        shared = capture(self.index)
        shared["instances"].append(dict(shared["instances"][0], id="other", load="second"))
        self.point(shared)
        ambiguous = self.invoke("select", POINT, observed=True, refusal=True)
        self.assertIn("shared_source", ambiguous["reasons"])
        chosen = dict(POINT, instance="marker")
        pick = self.invoke("select", chosen, observed=True)
        self.assertEqual(set(pick["shared"]), {"marker", "other"})
        self.authorize(scope="instance")
        self.invoke("plan", dict(EDIT, selection=chosen, scope="instance"), *self.rights,
                    observed=True, error="shared_instance")

    def test_only_the_independent_grant_and_exact_plan_can_write(self):
        self.invoke("plan", EDIT, observed=True, error="grant_required")
        self.authorize(permissions=["drive"])
        self.invoke("plan", EDIT, *self.rights, observed=True, error="grant_denied")
        self.authorize()
        self.invoke("plan", dict(EDIT, grant=True), *self.rights, observed=True, error="invalid_request")
        preview = self.invoke("plan", EDIT, *self.rights, observed=True)
        key = preview["plan"]["digest"]
        self.assertFalse(preview["committed"])
        self.assertEqual(preview["plan"]["before"]["runtime"], 24)
        self.assertEqual(preview["plan"]["after"]["runtime"], 48)
        self.invoke("commit", EDIT, *self.rights, observed=True, error="approval_required")
        self.invoke("commit", dict(EDIT, value=30), *self.rights, "--approve", key,
                    observed=True, error="approval_required")
        self.grant.write_bytes(self.grant.read_bytes() + b" ")
        self.invoke("commit", EDIT, *self.rights, "--approve", key, observed=True, error="grant_revoked")
        self.authorize()
        self.point(dict(self.observation, mountGeneration=3))
        self.invoke("commit", EDIT, *self.rights, "--approve", key, observed=True, error="stale_observation")
        self.point()
        self.authorize()
        refreshed = self.invoke("plan", EDIT, *self.rights, observed=True)
        (self.root / DATA["PIECE"]).write_bytes(self.initial[DATA["PIECE"]])
        self.invoke("commit", EDIT, *self.rights, "--approve", refreshed["plan"]["digest"],
                    observed=True, error="stale")

    def apply(self, request):
        self.authorize()
        preview = self.invoke("plan", request, *self.rights, "--observation-pin", self.pin, observed=True)
        digest = preview["plan"]["digest"]
        result = self.invoke("commit", request, *self.rights, "--approve", digest, observed=True)
        self.assertTrue(result["committed"])
        self.assertEqual(result["readback"], preview["plan"]["after"])
        self.assertEqual(result["undo"], preview["undo"])
        receipt = self.invoke("status", dict(operation=digest))["receipt"]
        self.assertEqual(receipt, result["receipt"])
        self.assertEqual((receipt["state"], receipt["after"]), ("committed", result["snapshot"]))
        self.invoke("commit", request, *self.rights, "--approve", digest,
                    observed=True, error="already_submitted")
        return result

    def test_reload_then_reauthorize_undo(self):
        done = self.apply(EDIT)
        self.assertEqual(done["readback"]["runtime"], 48)
        self.assertEqual(self.files()[DATA["HISTORY"]], self.initial[DATA["HISTORY"]])
        self.invoke("plan", done["undo"], *self.rights, observed=True, error="stale")
        self.index = self.invoke("discover")
        self.point(capture(self.index, value=48, frame=9))
        inverse = dict(done["undo"], selection=dict(POINT, frame=9, submission=10))
        undone = self.apply(inverse)
        self.assertEqual(undone["readback"]["runtime"], 24)
        self.assertFalse(undone["readback"]["overrideExists"])
        self.assertEqual(self.files(), self.initial)

    def test_restore_after_reload_does_not_author_a_constant(self):
        self.apply(EDIT)
        self.index = self.invoke("discover")
        self.point(capture(self.index, value=48, frame=11))
        restored = self.apply(dict(op="restore", selection=dict(POINT, frame=11, submission=12),
                                   address=ADDRESS, scope="source",
                                   expected=dict(effective=48, overrideExists=True)))
        self.assertEqual(restored["readback"]["layer"], "field")
        self.assertEqual(self.files(), self.initial)

    def test_protocol_rejects_bad_evidence_and_duplicate_arguments(self):
        self.invoke("discover", None, "--project", self.root, error="invalid_arguments")
        self.invoke("select", POINT, error="observation_required")
        self.invoke("select", POINT, "--observation-pin", "c" * 64, observed=True, error="pin_mismatch")
        self.invoke("inspect", b'{"address":{},"address":{}}', error="invalid_json")
        self.invoke("inspect", b" " * (MAX_REQUEST + 1), error="invalid_size")
        self.authorize()
        self.invoke("plan", b'{"op":"set","value":1.00000000000000000001}', *self.rights,
                    observed=True, error="lossy_request_number")
        self.invoke("select", POINT, *self.rights, observed=True, error="invalid_arguments")
        for change, error in ((dict(sourceRevision="d" * 64), "version_mismatch"),
                              (dict(runtimeId=True), "invalid_session"),
                              (dict(permissions=["editSource"]), "unexpected_authority"),
                              (dict(host=dict(self.observation["host"], assembly="../x.dll")), "invalid_host")):
            self.point(capture(self.index) | change)
            self.invoke("select", POINT, observed=True, error=error)
        wrong = capture(self.index)
        wrong["instances"][0]["layers"][0]["value"] = 7
        self.point(wrong)
        self.invoke("select", POINT, observed=True, error="layer_mismatch")

    def test_event_proof_is_read_only(self):
        events = self.folder / "events.json"
        pin = save(events, dict(schema="nova.outcome.events.v1", latestSeq=2,
                                faulted=False, supportsCapture=True, rows=[]))
        query = dict(seq=2, command="tap", viewport="main")
        report = self.invoke("trace", query, "--events", events, "--events-pin", pin,
                             observed=True, refusal=True)
        self.assertFalse(report["replay"])
        self.assertEqual(report["commandName"], "tap")
        self.assertEqual(report["status"], "insufficient")
        self.assertEqual(report["reason"], "host_unbound")
        self.invoke("trace", query, "--events", events, "--events-pin", "a" * 64,
                    observed=True, error="pin_mismatch")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work", type=Path, required=True, help="existing external NTFS test directory")
    origin = parser.add_mutually_exclusive_group()
    origin.add_argument("--isolated", action="store_true", help="copy only production dependencies")
    origin.add_argument("--agent", type=Path, help="installed nova_agent.py")
    parser.add_argument("--agent-pin", help="installPin of the installed component")
    args, tests = parser.parse_known_args()
    AgentCLI.work = args.work.resolve(strict=True)
    if not AgentCLI.work.is_dir() or AgentCLI.work.is_relative_to(ROOT):
        parser.error("use an external test directory")
    if args.agent_pin and not args.agent:
        parser.error("--agent-pin requires --agent")
    AgentCLI.launch = ["--install-pin", args.agent_pin] if args.agent_pin else []
    with TemporaryDirectory(dir=AgentCLI.work, prefix="工具 ") as temp:
        AgentCLI.entry = isolate(Path(temp)) if args.isolated else TOOLS / "nova_agent.py"
        if args.agent:
            AgentCLI.entry = args.agent.resolve(strict=True)
        unittest.main(argv=[sys.argv[0], *tests], verbosity=2)
