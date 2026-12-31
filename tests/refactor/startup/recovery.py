"""RFBOOT-02: python -B tests/refactor/startup/recovery.py --out <new outside directory>."""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import json
import os
from pathlib import Path
import shutil
import subprocess
import threading
import uuid

from run import EXPECTED, POINTS, ROOT, SOURCE, Run, digest, pipe, require, seal, send, snapshot


def journal(state):
    path = state / "selection.json"
    return json.loads(path.read_bytes()) if path.exists() else {}


def slot(state, key="Pending"):
    return state / uuid.UUID(journal(state)[key]["DirectoryId"]).hex


class Recovery(Run):
    def project(self, name, *files, parent=""):
        if name != "Host":
            return super().project(name, *files, parent=parent)
        host = super().project("Host", "VerifiedPackage.cs")
        for file in ("Program.cs", "GameSession.cs", "ActivationStore.cs"):
            self.stage(SOURCE / "Recovery" / file, host / file)
        return host

    @contextmanager
    def process(self, state, operation="boot", stop="-", fault="-", host=None):
        command = [host or self.host, operation, state, stop, str(fault)]
        self.record("start", case=state.name, command=list(map(str, command)), before=journal(state))
        with subprocess.Popen(command, cwd=self.out, env=self.env, stdout=subprocess.PIPE,
                              stdin=subprocess.PIPE, stderr=self.errors, encoding="utf-8") as child:
            timer = threading.Timer(45, child.kill)
            timer.start()
            try:
                yield child
                require(child.poll() is not None, f"{state}: child left running")
            finally:
                timer.cancel()
                if child.poll() is None:
                    child.kill()
                status = child.wait(timeout=10)
                self.record("exit", case=state.name, pid=child.pid, status=status, after=journal(state))
        require(snapshot(self.install) == self.frozen, "installed files changed")

    def read(self, child):
        line = child.stdout.readline()
        require(line, f"no receipt from {child.pid}: inspect stderr.log")
        receipt = json.loads(line)
        self.record("receipt", pid=child.pid, receipt=receipt)
        return receipt

    def finish(self, child, code=0):
        response = self.read(child)
        require(child.wait(timeout=10) == code and not child.stdout.read(),
                f"unexpected exit or extra output from {child.pid}: {response}")
        return response

    def pause(self, child, point):
        result = self.read(child)
        require(result == {"paused": point}, f"checkpoint {point}: {result}")

    def check(self, receipt, version, reason=None):
        expected = "B" if version == "C" else version
        require(receipt["points"] == POINTS and receipt["version"] == version
                and receipt["reason"] == reason and receipt["module"] == self.digests[expected]
                and receipt["allowed"] == EXPECTED[expected], f"expected {version}/{reason}: {receipt}")

    def publish(self, state, package=None, error=None):
        package = package or self.b
        with self.process(state, operation="stage", fault=package) as child:
            receipt = self.finish(child, int(error is not None))
            expected = {"error": error} if error else {"staged": digest(package / "manifest.json")}
            require(receipt == expected, f"staging {receipt} != {expected}")

    def boot(self, state, expected, reason=None):
        with self.process(state) as child:
            receipt = self.finish(child)
            self.check(receipt, expected, reason)
            return receipt

    def killed(self, state, point, staging=False):
        with self.process(state, "stage" if staging else "boot", point, self.b if staging else "-") as child:
            self.pause(child, point)
            child.kill()
            require(child.wait(timeout=10) != 0, "kill missed checkpoint")
            self.record("killed", case=state.name, point=point, pid=child.pid,
                        remaining=snapshot(state))

    def initial_update(self, issuer):
        self.b = self.out / "downloads/B"
        self.c = self.out / "downloads/C"
        state = self.out / "during_A"
        with self.process(state, stop="hold") as child:
            self.check(self.read(child), "A")
            self.pause(child, "hold")
            fields = self.issue(issuer, "B", self.b)
            # A different signed release for explicit retry after an interrupted B.
            # Same rule image, new manifest identity; no automatic retry of B.
            shutil.copytree(self.b, self.c)
            seal(issuer, self.c, fields | {"version": "C"})
            self.record("reissued", digests=snapshot(self.c))
            self.publish(state)
            send(child, "continue")
            self.check(self.finish(child), "A")
        receipt = self.boot(state, "B")
        require(receipt["attempt"] and not journal(state)["Attempt"], "B did not commit")

    def recovery(self):
        # The publisher has exited. Move its downloads out of reach, keep the installed
        # slot, and require a clean process to use it without the original source.
        download = self.out / "downloads"
        parked = self.out / "unmounted"
        download.rename(parked)
        try:
            require(not self.b.exists(), "publication source is still available")
            require(self.boot(self.out / "during_A", "B")["attempt"] is None, "retried confirmed B")
        finally:
            parked.rename(download)

        # Before publication there is no candidate. After publication but before any
        # activation, a complete B may safely start for the first time.
        for point, expected in (("ready.before", "A"), ("ready.after", "B")):
            state = self.out / point
            self.killed(state, point, staging=True)
            self.boot(state, expected)

        for point in ("attempt.before", "attempt.after", "selected", "initialized", "frame",
                      "healthy", "confirmed.before", "confirmed.after"):
            state = self.out / point
            self.publish(state)
            self.killed(state, point)
            if point == "confirmed.after":
                self.boot(state, "B")
            else:
                self.assert_recovery(state)

        for fault, message in (("init", "init_failed"), ("frame", "invalid_frame"), ("health", "no_health")):
            state = self.out / ("fault_" + fault)
            self.publish(state)
            with self.process(state, fault=fault) as failed:
                require(self.finish(failed, 1) == {"error": message}, f"{fault} not observed")
            self.assert_recovery(state)
        self.failures()
        self.locked_journal()
        self.write_barriers()
        self.races()

    def assert_recovery(self, state):
        self.boot(state, "A", "unconfirmed")
        self.boot(state, "A")
        self.publish(state, error="quarantined")
        self.publish(state, self.c)
        self.boot(state, "C")

    def failures(self):
        state = self.out / "bad_download"
        broken = self.out / "broken"
        shutil.copytree(self.b, broken)
        (broken / "manifest.sig").write_bytes(b"X" * 64)
        self.publish(state, broken, error="signature")
        self.boot(state, "A")
        self.publish(state)
        (slot(state) / "Eligibility.dll").unlink()
        self.boot(state, "A", "candidate_changed")
        self.publish(state, self.c)
        self.boot(state, "C")

        state = self.out / "blocked_write"
        self.publish(state)
        (state / "attempt.next").mkdir()
        self.boot(state, "A", "attempt_write")
        (state / "attempt.next").rmdir()
        self.boot(state, "A")
        self.publish(state, self.c)
        self.boot(state, "C")

        state = self.out / "confirmed_corrupt"
        self.publish(state)
        self.boot(state, "B")
        self.publish(state, self.c)
        self.boot(state, "C")
        # Prefer the last confirmed compatible slot, then the bundled baseline.
        (slot(state, "Current") / "Rule.dll").write_bytes(b"incomplete")
        self.boot(state, "B", "confirmed_changed")
        (slot(state, "Current") / "manifest.sig").unlink()
        self.boot(state, "A", "confirmed_changed")
        self.boot(state, "A")

        # No usable combination: fail without running game code, then repair and retry.
        state = self.out / "no_baseline"
        clone = self.out / "broken_install"
        shutil.copytree(self.install, clone)
        (clone / "baseline/Rule.dll").unlink()
        with self.process(state, host=clone / "Host.exe") as child:
            require(self.finish(child, 1) == {"error": "module"}, "invalid baseline ran")
        self.boot(state, "A")

    def locked_journal(self):
        state = self.out / "journal_busy"
        self.publish(state)
        original = journal(state)
        # A Windows reader can permit reads without permitting replacement.
        with (state / "selection.json").open("rb"):
            self.boot(state, "A", "attempt_write")
            require((state / "attempt.next").is_file(), "lost durable intent")
            self.boot(state, "A", "unconfirmed")
            require(journal(state) == original, "locked journal changed")
        self.assert_recovery(state)

        # The last confirmed version takes precedence over the bundled A.
        state = self.out / "confirmed_busy"
        self.publish(state)
        self.boot(state, "B")
        self.publish(state, self.c)
        with (state / "selection.json").open("rb"):
            self.boot(state, "B", "attempt_write")
            self.boot(state, "B", "unconfirmed")
        self.boot(state, "B", "unconfirmed")
        self.publish(state, self.c, error="quarantined")
        self.boot(state, "B")

        # A superseded process must not confirm while the replacement was
        # blocked, even though its generation still matches the old journal.
        state = self.out / "stale_busy"
        self.publish(state)
        with self.process(state, stop="healthy") as stale:
            self.pause(stale, "healthy")
            with (state / "selection.json").open("rb"):
                self.boot(state, "A", "unconfirmed")
            send(stale, "continue")
            require(self.finish(stale, 1) == {"error": "stale_health"}, "busy stale confirmation")
        self.assert_recovery(state)

    def write_barriers(self):
        state = self.out / "reject_directory"
        self.publish(state)
        with self.process(state, stop="healthy") as stale:
            self.pause(stale, "healthy")
            original = journal(state)
            (state / "reject.next").mkdir()
            self.boot(state, "A", "unconfirmed")
            require(journal(state) == original, "blocked reject changed journal")
            (state / "reject.next").rmdir()
            # Restoration of all paths must not restore the superseded permit.
            send(stale, "continue")
            require(self.finish(stale, 1) == {"error": "stale_health"}, "revived stale process")
        self.assert_recovery(state)

        # Deny every journal temp path and prevent replacement of the journal.
        # The independent writer token must prevent even the first retry of B.
        state = self.out / "all_temps_blocked"
        self.publish(state)
        original = journal(state)
        temps = [state / (name + ".next") for name in ("ready", "attempt", "confirmed", "reject")]
        for path in temps:
            path.mkdir()
        with (state / "selection.json").open("rb"):
            self.boot(state, "A", "attempt_write")
            self.boot(state, "A", "unconfirmed")
            require(journal(state) == original, "unexpected durable journal change")
        for path in temps:
            path.rmdir()
        self.assert_recovery(state)

        state = self.out / "no_writer"
        self.publish(state)
        with (state / "writer.lock").open("rb"):
            with self.process(state) as blocked:
                require(self.finish(blocked, 1) == {"error": "writer_unavailable"},
                        "boot without an exclusive writer")
        self.boot(state, "B")

        state = self.out / "failed_confirmation"
        self.publish(state)
        (state / "confirmed.next").mkdir()
        with self.process(state) as failed:
            require("error" in self.finish(failed, 1), "confirmation should have failed")
        (state / "confirmed.next").rmdir()
        self.assert_recovery(state)

        state = self.out / "failed_stage"
        state.mkdir()
        (state / "ready.next").mkdir()
        with self.process(state, operation="stage", fault=self.b) as failed:
            require("error" in self.finish(failed, 1), "publication should have failed")
        (state / "ready.next").rmdir()
        self.boot(state, "A")
        self.publish(state)
        self.boot(state, "B")

        state = self.out / "lost_permit"
        self.publish(state)
        with self.process(state, stop="healthy") as stale:
            self.pause(stale, "healthy")
            (state / "writer.lock").write_bytes(b"partial")
            send(stale, "continue")
            require(self.finish(stale, 1) == {"error": "stale_health"}, "invalid permit")
        self.assert_recovery(state)

    def races(self):
        state = self.out / "stale_confirmation"
        self.publish(state)
        with self.process(state, stop="healthy") as stale:
            self.pause(stale, "healthy")
            prior = journal(state)
            require(prior["Attempt"], "expected pending attempt")
            self.boot(state, "A", "unconfirmed")
            self.publish(state, self.c)
            self.boot(state, "C")
            current = journal(state)
            require(current["Generation"] > prior["Generation"], "generation did not advance")
            send(stale, "continue")
            require(self.finish(stale, 1) == {"error": "stale_health"}, "stale confirmation accepted")
            require(current == journal(state), "stale writer changed selection")
        self.boot(state, "C")

        state = self.out / "mutated_before_confirm"
        self.publish(state)
        with self.process(state, stop="healthy") as pending:
            self.pause(pending, "healthy")
            (slot(state) / "Rule.dll").unlink()
            send(pending, "continue")
            require(self.finish(pending, 1) == {"error": "candidate_changed"}, "changed slot confirmed")
        self.assert_recovery(state)


def run(out):
    require(os.name == "nt", "Windows required")
    out = Path(out).resolve()
    require(not out.is_relative_to(ROOT.resolve()), "output must be outside the repository")
    out.mkdir(parents=True, exist_ok=False)
    with (out / "build.log").open("w", encoding="utf-8") as log, \
            (out / "stderr.log").open("w", encoding="utf-8") as errors:
        h = Recovery(out, log, errors)
        h.inputs[Path(__file__).relative_to(ROOT).as_posix()] = digest(Path(__file__))
        issuer = h.prepare()
        with pipe([issuer], out, h.env, errors, 600) as signer:
            h.client(signer)
            h.initial_update(signer)
        h.recovery()
        for source, expected in h.inputs.items():
            require(digest(ROOT / source) == expected, f"{source} changed during test")
        result = dict(task="RFBOOT-02", inputs=h.inputs, modules=h.digests, install=h.frozen,
                      interruptions=[e["point"] for e in h.events if e["action"] == "killed"],
                      cases=sorted(set(e["case"] for e in h.events if e["action"] == "start")),
                      processes=sum(e["action"] == "exit" for e in h.events))
        (out / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
        print(f"RFBOOT-02 passed: {len(result['cases'])} cases, "
              f"{len(result['interruptions'])} interruptions, {result['processes']} processes, {out}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True, help="new directory outside checkout")
    run(parser.parse_args().out)
