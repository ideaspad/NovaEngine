"""RFEDIT-02. Keep A displayed while another preview process opens the isolated B.

Reserve Windows-CoreCLR, Windows-D3D12, device:gpu-10de-24c9 and device:gpu-01.
The two games receive only OPEN and CLOSE. No changes are applied to A.
"""
import argparse
from contextlib import contextmanager, ExitStack
from copy import deepcopy
import json
import os
from pathlib import Path
import shutil
import sys
from threading import Timer
import uuid

import current

ROOT = current.drive.ROOT
sys.path[:0] = [str(ROOT / "tools/qa_cli"), str(ROOT / "tools/asset_baker")]
try:
    from nova_baker import placement_patch
    import preview_override
finally:
    del sys.path[:2]

TASK = "RFEDIT-02-LIVE"
drive, frame = current.drive, current.frame
digest, inventory, require = current.digest, current.inventory, current.require


def policy():
    target = dict(rootGuid="c300000000000021", placements=["17", "4"], node="9", component="11",
                  typeGuid="d100000000000001", stableId="2", field="opacity")
    return dict(target=target, point=[680, 258], expected=dict(effective=1, overrideExists=False),
                write=0.5, region=[668, 246, 692, 270], size=[960, 540], red=[255, 176], tolerance=1)


def _write(path, obj):
    text = json.dumps(obj, sort_keys=True, ensure_ascii=False, allow_nan=False, separators=(",", ":"))
    with path.open("xb") as stream:
        stream.write((text + "\n").encode())
    return digest(path)


def _stamp(path):
    files = inventory(path)
    times = {p.relative_to(path).as_posix(): p.stat().st_mtime_ns for p in (path, *path.rglob("*"))}
    return files, times


def _stage_candidate(project, original, files):
    require(type(files) is dict and files.keys() == original.keys()
            and all(type(k) is str and type(v) is bytes for k, v in files.items()), "wrong candidate files")
    frozen = files.copy()
    rule = policy()
    placement_patch.verify_patch(original, frozen, rule["target"], expected=rule["expected"], raw_value=b"0.5")
    project.mkdir(parents=True)
    for name in original:
        target = project / name
        target.parent.mkdir(parents=True, exist_ok=True)
        with target.open("xb") as stream:
            stream.write(frozen[name])
    require(frame.snapshot(project) == frozen, "candidate differs from proposed bytes")


def _first_b(s):
    # RFLOAD-02's fixed sequence expects A on OPEN. B starts directly at
    # half opacity with the original 80-pixel button and a fresh layout.
    s.seq = 1
    sent = s.now()
    s.proc.stdin.write("1 OPEN\n")
    s.proc.stdin.flush()
    game, shown, reply = s.read("RF_GAME"), s.read("RF_FRAME"), s.read("RF_REPLY")
    cmd = dict(seq=1, command="1 OPEN", sendQpc=sent, receivedQpc=s.now(), processes=s.processes())
    drive.log(s.commands, **cmd)
    frame.match(cmd, dict(processes=1), "job")
    frame.match(reply, dict(command="OPEN", ok=True, reason=None), "reply")
    frame.match(shown, dict(command="OPEN", pid=s.proc.pid, frame=1, gameFrames=1, layout=1, drawLayout=1,
                            input=None, inputFrame=0, inputLayout=0, qpcFrequency=s.frequency,
                            applicationBuild=s.report["buildId"], languageBuild=s.report["languageBuildId"],
                            width=frame.WIDTH, height=frame.HEIGHT, staged=True, stageAttempted=True,
                            useCandidate=True, vendor=0x10de, adapter=0x24c9), "candidate")
    files = frame.snapshot(s.work)
    revision = frame.digest(files)
    require(revision == drive.snapshot_id(s.files), "changed candidate")
    frame.match(game, dict(frame=1, inputFrame=0, inputLayout=0, layout=1, drawLayout=1,
                           clicks=0, clicked=0, hit=0, consumed=False, published=True,
                           sourceDigest=revision, error=None), "candidate")
    frame.verify_reads(files, "OPEN", game)
    frame.bursts(game, 1, 1, [frame.decode(files[frame.f.FX_PATH])["emitters"][0]] * 2)
    model = frame.projection(files)
    draws, instances = (frame.bindings(game[k], model, revision, 1, revision) for k in ("draws", "instances"))
    require(draws == instances, "candidate bindings differ from draws")
    frame.check_draws(shown["draws"], draws)
    image = frame.check_receipt(s.out, shown, draws, None, cmd)
    require(drive.check_pixels(s.out / "readbacks/1.rgba", 80, True) == image, "changed candidate pixels")
    s.images["1.rgba"] = image
    s.shown = s.layout = s.frame = 1
    row = {k: game[k] for k in ("session", "frame", "layout", "drawLayout", "inputFrame", "inputLayout",
                               "hit", "consumed", "clicked", "clicks", "published", "error", "bursts")}
    row.update(pid=s.proc.pid, input=None, activeDigest=revision, projectDigest=revision,
               draws=draws, instances=instances, readback=image, receipt={k: shown[k] for k in current.RECEIPT})
    return dict(session=s.session, frames={1: row}, latest=1, timings=[],
                projectDigest=revision, sourceDigest=revision, layout=1)


class _Candidate(current.Display):
    def __init__(self, session):
        self._session = session
        self.root, self.project = session.out, session.work
        self._proof = _first_b(session)
        self._pin = current.proof_pin(self._proof)
        self._records = {n: digest(self.root / n) for n in current.RECORDS[:3]}
        self._ensure_open()

    def observe(self):
        self._ensure_open()
        s = self._session
        require(inventory(self.project) == s.files == inventory(self.root / "project"), "changed candidate")
        require(inventory(self.root / "app") == s.report["files"], "changed application")
        require(all(digest(self.root / n) == h for n, h in self._records.items()), "changed candidate records")
        require(inventory(self.root / "readbacks") == s.images, "changed candidate pixels")
        require(current.proof_pin(self._proof) == self.pin, "changed candidate view")
        self._ensure_open()
        return deepcopy(self._proof)


@contextmanager
def _open_b(out, before, report):
    app, captures, tmp = (out / name for name in ("app", "readbacks", "temp"))
    captures.mkdir()
    tmp.mkdir()
    token = uuid.uuid4().hex
    system = os.environ["SystemRoot"]
    env = dict(SystemRoot=system, WINDIR=system, PATH=str(Path(system) / "System32"),
               NOVA_PREVIEW_ROOT=str(out / "work"), TEMP=str(tmp), TMP=str(tmp), DOTNET_CLI_HOME=str(tmp),
               USERPROFILE=str(tmp), APPDATA=str(tmp), LOCALAPPDATA=str(tmp),
               SystemDrive=Path(system).drive, ProgramData=os.environ["ProgramData"],
               DOTNET_ROOT=str(app / "dotnet"), DOTNET_ROOT_X64=str(app / "dotnet"),
               DOTNET_MULTILEVEL_LOOKUP="0", DOTNET_EnableDiagnostics="0", DOTNET_NOLOGO="1")
    with ExitStack() as stack:
        errors = stack.enter_context((out / "stderr.log").open("xb"))
        proc = stack.enter_context(drive.launch([app / report["entry"], token], captures, env, errors))
        timer = Timer(180, proc.kill)
        timer.start()
        try:
            with drive.observed(proc, out) as processes:
                s = drive.Session(out, proc, token, before.copy(), stack, processes, report)
                try:
                    yield s
                finally:
                    if proc.poll() is None and s.frame == 1:
                        s.command("CLOSE")
                        proc.stdin.close()
                require(proc.wait(timeout=15) == 0 and not proc.stdout.read(), "unclean candidate shutdown")
                require(processes() == 1, "unexpected candidate child")
        finally:
            timer.cancel()
            if proc.poll() is None:
                proc.kill()


class _Source(current.Display):
    def __init__(self, session, build, pin, reordered):
        super().__init__(session)
        self._build, self._build_pin, self._reordered = build, pin, reordered
        self._candidate = None
        self._during = None

    @property
    def policy(self):
        return policy()

    @contextmanager
    def preview(self, files):
        base = self.observe()
        target = self.root.parent / "b"
        require(not target.exists() and self._candidate is None, "duplicate candidate")
        _stage_candidate(target / "project", frame.snapshot(self.project), files)
        self.recheck(base)
        with _recording(target, self._build, self._build_pin, self._reordered, parent=self) as b:
            proposal = b.observe()
            require(proposal["session"] != base["session"]
                    and proposal["frames"][1]["pid"] != base["frames"][1]["pid"], "reused parent host")
            self.recheck(base)
            self._during = self._session.now()
            yield b
            b.recheck(proposal)
            self.recheck(base)
        self.recheck(base)
        self._candidate = digest(target / "summary.json")


def _tools():
    modules = (current, drive, frame, drive.fixture, preview_override, placement_patch)
    files = [Path(__file__), *(Path(m.__file__) for m in modules)]
    return {p.relative_to(ROOT).as_posix(): digest(p) for p in files}


def _closed(live, proof):
    try:
        live.recheck(proof)
    except ValueError as exc:
        require(str(exc) == "closed host", "unexpected rejection")
    else:
        raise ValueError("closed session still usable")


@contextmanager
def _recording(out, build, pin, reordered, *, parent=None):
    report = current.host(build, pin)
    scripts = _tools()
    project, work, app = (out / name for name in ("project", "work", "app"))
    shutil.copytree(project, work)
    shutil.copytree(build / "app", app)
    require(inventory(app) == report["files"], "changed preview deployment")
    original, staged = _stamp(project), _stamp(work)
    require(original[0] == staged[0], "changed project on relocation")
    open_host = current._open if parent is None else _open_b
    with open_host(out, original[0], report) as session:
        live = _Source(session, build, pin, reordered) if parent is None else _Candidate(session)
        try:
            proof = live.observe()
            observed = session.now()
            yield live
            live.recheck(proof)
            rechecked = session.now()
        finally:
            live._session = None
    _closed(live, proof)
    require(session.proc.returncode == 0 and session.seq == 2, "unclean host shutdown")
    require(original == _stamp(project) and staged == _stamp(work), "project was written")
    require(inventory(out / "readbacks") == session.images, "changed readbacks")
    require(inventory(app) == report["files"] and current.host(build, pin) == report, "host changed")
    require(scripts == _tools(), "preview tools changed")
    role = "a" if parent is None else "b"
    pair = (dict(duringQpc=live._during, candidatePin=live._candidate)
            if parent is None else dict(parentPin=parent.pin))
    summary = dict(task=TASK, role=role, reordered=reordered, **pair, driver=digest(Path(__file__)),
                   build=pin, buildId=report["buildId"], sdk=report["sdk"], types=report["types"],
                   fixture=digest(Path(drive.fixture.__file__)), scripts=scripts,
                   records={name: digest(out / name) for name in current.RECORDS},
                   before=proof["projectDigest"], after=proof["projectDigest"],
                   pid=session.proc.pid, session=session.session, processes=1, qpcFrequency=session.frequency,
                   frames=session.frame, saves=session.saved, commands=session.seq,
                   clicks=session.clicks, timings=session.timings, readbacks=session.images,
                   observedQpc=observed, recheckedQpc=rechecked, hostClosed=True, livePin=live.pin)
    record = _write(out / "summary.json", summary)
    require(current.proof_pin(frame.inspect_trace(out, pin=record)) == live.pin, "live replay mismatch")


def _source(project, types, reordered):
    drive.project_a(project, types)
    if reordered:
        path = project / frame.f.SCENE_PATH
        scene = frame.decode(path.read_bytes())
        scene["children"].reverse()
        path.write_bytes((json.dumps(scene, ensure_ascii=False, indent=2) + "\n").encode())


def _output(build, types, out):
    require(os.name == "nt", "requires the reserved Windows host")
    build, types, out = build.resolve(strict=True), types.resolve(strict=True), out.resolve()
    require(not out.exists() and not any(out.is_relative_to(p) for p in (ROOT, build, types.parent)),
            "use a fresh directory outside sources, declarations and build")
    return build, types, out


@contextmanager
def display(build, pin, types, out, *, reordered=False):
    """Provide one read-only A and its single-use isolated preview callback."""
    build, types, out = _output(build, types, out)
    current.host(build, pin)
    _source(out / "a/project", types, reordered)
    with _recording(out / "a", build, pin, reordered) as live:
        yield live


def _stale(live, proof, request):
    old = deepcopy(proof)
    old["session"] = old["frames"][1]["session"] = uuid.uuid4().hex
    try:
        preview_override.propose(live, old, request, live.preview)
    except ValueError as exc:
        reason = str(exc)
        require("stale" in reason or "changed" in reason, "unexpected refusal")
        require(not (live.root.parent / "b").exists(), "started preview for stale proof")
        live.recheck(proof)
        return dict(status="rejected", reason=reason, candidateStarted=False, hostClosed=False,
                    livePin=live.pin, writesAuthorized=False)
    raise ValueError("accepted stale proof")


def _trial(build, pin, types, out, reordered):
    with display(build, pin, types, out, reordered=reordered) as live:
        proof = live.observe()
        rule = live.policy
        request = preview_override.prepare_request(live, proof, point=rule["point"],
                                                   address=rule["target"], value=rule["write"])
        request_pin = _write(out / "request.json", request)
        stale_pin = _write(out / "stale.json", _stale(live, proof, request))
        report = preview_override.propose(live, proof, request, live.preview)
        live.recheck(proof)
        require(report["status"] == "previewed" and report["writesAuthorized"] is False
                and report["request"] == request and report["comparison"]["changedPixels"] == 576
                and report["comparison"]["region"] == rule["region"], "incomplete proposal")
        report_pin = _write(out / "report.json", report)
    return dict(a=digest(out / "a/summary.json"), b=digest(out / "b/summary.json"),
                request=request_pin, report=report_pin, stale=stale_pin)


def run(build, pin, types, out):
    build, types, out = _output(build, types, out)
    scripts = _tools()
    out.mkdir(parents=True)
    try:
        cases = {name: _trial(build, pin, types, out / name, name == "reordered")
                 for name in ("normal", "reordered")}
        require(_tools() == scripts, "changed experiment")
        summary = dict(task=TASK, build=pin, scripts=scripts, cases=cases, writesAuthorized=False)
        return dict(out=str(out), pin=_write(out / "summary.json", summary))
    except Exception as exc:
        _write(out / "failure.json", dict(task=TASK, build=pin, scripts=scripts, error=str(exc)))
        raise


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("build", "types", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--pin", required=True, help="SHA-256 of RFLOAD-02 report.json")
    print(json.dumps(run(**vars(parser.parse_args()))))
