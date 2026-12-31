"""RFFLOW-02. Change only the private project's Scene while the game awaits a reply.

The caller authenticates the regression capture and owns the child process.
This replay cannot write back into the capture, the user's game or the checkout.
The broken Scene and both approved versions remain in the sealed regression.
"""

import ctypes
from hashlib import sha256
import json
import os
from pathlib import Path
import stat
import sys
from tempfile import NamedTemporaryFile
from uuid import UUID

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE))
try:
    import edit
finally:
    del sys.path[0]


SCENE = "assets/scene.json"
PHASES = ("save", "broken", "repair")


def _require(condition, message):
    if not condition:
        raise ValueError(message)


def _qpc():
    # Stopwatch.GetTimestamp() uses the same counter in the Windows game.
    value = ctypes.c_longlong()
    _require(os.name == "nt" and ctypes.windll.kernel32.QueryPerformanceCounter(ctypes.byref(value)),
             "Windows QPC required")
    return value.value


def _encode(value):
    return json.dumps(value, ensure_ascii=False, allow_nan=False, sort_keys=True, separators=(",", ":")).encode()


def _hash(raw):
    return sha256(raw).hexdigest()


def _hashes(files):
    return {name: _hash(data) for name, data in files.items()}


def _revision(hashes):
    stream = sha256()
    for name in sorted(hashes, key=lambda s: s.encode("utf-16be")):
        stream.update(name.encode() + b"\0" + bytes.fromhex(hashes[name]))
    return stream.hexdigest()


def _plain(path, *, directory=False):
    item = path.lstat()
    kind = stat.S_ISDIR(item.st_mode) if directory else stat.S_ISREG(item.st_mode) and item.st_nlink == 1
    _require(kind and not getattr(item, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT,
             f"expected an independent ordinary path: {path}")
    return item.st_dev, item.st_ino, item.st_size, item.st_mtime_ns


def _directory(path):
    for part in (path, *path.parents):
        _plain(part, directory=True)
    return path.resolve(strict=True)


def _snapshot(root):
    data, stamps = {}, {}
    pending = [root]
    while pending:
        parent = pending.pop()
        name = parent.relative_to(root).as_posix()
        _require(name in (".", "art", "assets"), f"unexpected project directory: {name}")
        _plain(parent, directory=True)
        for path in parent.iterdir():
            if path.is_dir():
                pending.append(path)
            else:
                key = path.relative_to(root).as_posix()
                stamps[key] = _plain(path)
                data[key] = path.read_bytes()
                _require(stamps[key] == _plain(path), f"changed while reading: {key}")
    return data, stamps


def _archive(order, broken):
    """Validate the actual approval, source closure and applied bytes before copying A."""
    root = order.parent
    _require(order.name == "normal" and broken == root / "project/broken/project", "wrong regression inputs")
    manifest = json.loads((root / "summary.json").read_bytes())
    _require(manifest["task"] == "RFFLOW-01" and manifest["schema"] == 1, "wrong regression")
    pins = manifest["files"]

    def artifact(name):
        path = order / name
        _plain(path)
        data = path.read_bytes()
        _require(_hash(data) == pins["normal/" + name], f"changed regression: {name}")
        return data

    def source(folder):
        data, _ = _snapshot(folder)
        prefix = folder.relative_to(root).as_posix() + "/"
        expected = {k[len(prefix):]: v for k, v in pins.items() if k.startswith(prefix)}
        _require(_hashes(data) == expected, f"wrong archived project: {prefix}")
        return data

    a = source(order / "initial")
    b = source(order / "candidate")
    bad = source(broken)
    _require(len(a) == 11 and b == source(order / "work") and a == source(root / "project/normal/project"),
             "missing source or wrong applied project")
    for other in (b, bad):
        _require(other == a | {SCENE: other[SCENE]} and other != a, "unexpected dependency change")
    document = json.loads(a[SCENE])
    right = document["children"][1]
    _require(right["localId"] == "17" and right["prefab"] == {"key": "ui/card"}
             and "overrides" not in right, "not the inherited right placement")
    right["prefab"] = {"guid": "c300000000000099"}
    _require(_encode(document) == _encode(json.loads(bad[SCENE])), "not the bad reference fixture")

    record = artifact("edit.json")
    evidence = json.loads(record)
    clear = json.loads(artifact("evidence/clear.json"))
    ticket = evidence["ticket"]
    result = edit.verify(order / "initial", clear, artifact("evidence/clear.rgba"), ticket, order / "candidate")
    _require(_encode(result) == _encode(evidence["proposal"]) == _encode(evidence["verified"])
             and result["writesAuthorized"] is False and result["edit"]["file"] == SCENE
             and len(result["edit"]["replacement"].encode()) == len(b[SCENE]) - len(a[SCENE]) == 104,
             "unexpected edit scope")
    change = evidence["write"]
    _require(change["scope"] == "disposable-test-copy" and change["file"] == SCENE
             and change["ticketId"] == ticket["ticketId"] == result["ticketId"]
             and change["before"] == _hash(a[SCENE]) and change["after"] == _hash(b[SCENE])
             and 0 < change["approvedNs"] <= change["appliedNs"], "missing project approval")
    applied = json.loads(artifact("evidence/applied.json"))
    _require(applied["session"] == ticket["session"] and applied["revision"] == result["after"]
             and applied["hashes"] == _hashes(b) and applied["fault"] is None
             and applied["game"]["left"]["opacity"] == 1 and applied["game"]["right"]["opacity"] == .5,
             "unconfirmed approval result")
    return (a, b, bad, b), ticket["ticketId"], _hash(record)


class SaveCycle:
    """One source-mode game, three ordered handshakes and no automatic retries."""

    def __init__(self, parent: Path, order: Path, broken: Path):
        order, broken = _directory(order), _directory(broken)
        parent = Path(parent).absolute()
        home = _directory(parent.parent)
        _require(parent.name and parent.name not in (".", "..") and not os.path.lexists(parent)
                 and not home.is_relative_to(ROOT) and not home.is_relative_to(order.parent),
                 "expected a fresh disposable directory outside the checkout and regression")
        self._sources, self._ticket, self._pin = _archive(order, broken)
        self._parent = home / parent.name
        self._parent.mkdir()
        self._log = self._parent / "saves.jsonl"
        self._project = self._parent / "work"
        self._project.mkdir()
        for key, data in self._sources[0].items():
            target = self.project / key
            target.parent.mkdir(exist_ok=True, parents=True)
            with target.open("xb") as stream:
                stream.write(data)
        self._root_id = _plain(self.project, directory=True)[:2]
        files, self._stamps = _snapshot(self.project)
        _require(files == self._sources[0], "copy mismatch")
        self._active = True
        self._pid, self._session = None, None
        self._start = _qpc()
        self._records = []

    @property
    def project(self):
        return self._project

    def _check(self, index):
        _require(_directory(self._parent) == self._parent and
                 _plain(self.project, directory=True)[:2] == self._root_id, "working directory replaced")
        actual, stamps = _snapshot(self.project)
        _require(actual == self._sources[index] and stamps == self._stamps, "working copy changed")
        if self._records:
            _plain(self._log)
            _require(self._log.read_bytes() == b"".join(self._records), "save log changed")
        else:
            _require(not os.path.lexists(self._log), "unexpected save log")

    def _message(self, request, pid, phase):
        _require(type(request) is dict and request.get("phase") == phase
                 and type(request.get("pid")) is type(pid) is int and request["pid"] == pid > 0,
                 "unexpected phase or process")
        session = request.get("session")
        _require(type(session) is str and UUID(session).int > 0, "invalid session")
        if self._session is None:
            self._pid, self._session = pid, session
        _require((pid, session) == (self._pid, self._session), "changed session")

    def step(self, request, *, pid):
        """Return a reply only after rereading the whole private project."""
        _require(self._active and len(self._records) < len(PHASES), "no pending save")
        self._active = False
        begin = _qpc()
        i = len(self._records)
        phase = PHASES[i]
        self._message(request, pid, phase)
        _require(set(request) == {"phase", "session", "pid", "qpc", "revision"}
                 and type(request["qpc"]) is int and self._start <= request["qpc"] <= begin,
                 "unexpected request or time")
        # A rejected reload leaves the active game on B, even while the bad
        # reference is still on disk. The next repair therefore also expects B.
        expected_active = self._sources[min(i, 1)]
        _require(request["revision"] == _revision(_hashes(expected_active)), "stale active snapshot")
        before = _hashes(self._sources[i])
        files = self._sources[i + 1]
        self._check(i)
        target = self.project / SCENE
        # The game is paused in the handshake. This single-writer protocol
        # applies only to the private copy, never to a shared editor project.
        output = NamedTemporaryFile(dir=self._parent, suffix=".scene", delete=False)
        staging = Path(output.name)
        try:
            with output:
                output.write(files[SCENE])
                output.flush()
                os.fsync(output.fileno())
            self._check(i)
            os.replace(staging, target)
        finally:
            staging.unlink(missing_ok=True)
        self._stamps[SCENE] = _plain(target)
        self._check(i + 1)
        after = _hashes(files)
        reply = dict(phase=phase, session=self._session, sha256=after[SCENE])
        self._start = _qpc()
        record = dict(request=request, reply=reply, before=before, after=after, revisionBefore=_revision(before),
                      revisionAfter=_revision(after), beginQpc=begin, endQpc=self._start, writeSet={SCENE: after[SCENE]})
        line = _encode(record) + b"\n"
        with self._log.open("ab" if self._records else "xb") as stream:
            stream.write(line)
            stream.flush()
            os.fsync(stream.fileno())
        self._records.append(line)
        self._active = True
        return reply

    def finish(self, done, *, pid):
        _require(self._active and len(self._records) == len(PHASES), "incomplete or closed cycle")
        self._active = False
        self._message(done, pid, "done")
        _require(set(done) == {"phase", "session", "pid", "file", "sha256"} and done["file"] == "interaction.json"
                 and type(done["sha256"]) is str and len(done["sha256"]) == 64
                 and all(c in "0123456789abcdef" for c in done["sha256"]), "invalid terminal receipt")
        self._check(3)
        hashes = _hashes(self._sources[-1])
        return dict(schema=1, session=self._session, pid=pid, ticketId=self._ticket, editPin=self._pin,
                    logPin=_hash(self._log.read_bytes()), finalRevision=_revision(hashes), hashes=hashes,
                    steps=len(self._records), done=done)
