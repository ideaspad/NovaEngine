"""Drive the installed, read-only Nova Agent and retain input and output for every query."""
from base64 import b64decode, b64encode
from copy import deepcopy
import json
from pathlib import Path
import subprocess
import sys

from recordings import document, inventory, need, pin

YES, NO, UNKNOWN = "occurred", "not_occurred", "insufficient"


def witness(path, digest):
    data = path.read_bytes()
    need(pin(data) == digest and len(data) <= 256 << 10, "Unknown or oversized business witness")
    return dict(sha256=digest, document64=b64encode(data).decode("ascii"))


class Agent:
    def __init__(self, root, install_pin, out):
        self.out = out
        manifest = (root / "agent-sdk.json").read_bytes()
        files = inventory(root)
        need(pin(manifest) == install_pin and files == {**json.loads(manifest)["files"],
             "agent-sdk.json": install_pin}, "Changed Agent installation")
        self.cmd = [sys.executable, "-I", "-B", "-S", "-X", "utf8", str(root / "nova_agent.py"),
                    "--install-pin", install_pin]
        self.agent_pin = install_pin
        self.reports = {}
        doctor = self.call("doctor", "doctor")
        need(doctor["installPin"] == install_pin, "Wrong installed tool")
        sys.path[:0] = [str(root / "tools" / name) for name in ("qa_cli", "asset_baker", "binding_generator")]
        import agent_frames
        need(Path(agent_frames.__file__).resolve() == root / "tools/qa_cli/agent_frames.py", "Wrong adapter")
        self.slice = agent_frames.slice_capture
        self.witness_digest = agent_frames.witness_digest

    def attest(self, log, frame, measure, before, after, proof, through=None, *, target=None):
        # Always use the unsliced, closed host recording plus the independently
        # verified ledger or trajectory. Never mint a pin in query() from a clip.
        if through is None:
            through = frame
        need(log.get("closed") and "facts" not in log and log["returncode"] == 0 and
             log["exit"]["frames"] == len(log["frames"]) and
             all(any(row is sample for row in log["frames"]) for sample in (frame, through)),
             "A witness requires the original closed recording")
        fact = dict(seq=frame["latestSeq"], session=frame["session"], measure=measure,
                    requestId=frame["observation"]["decision"]["request"], before=before, after=after,
                    target=after if target is None else target, feedback=True, **proof,
                    frame=frame["number"], through=through["number"])
        return fact, self.witness_digest(log["start"], log["frames"], fact)

    def call(self, name, *args, expect=0):
        cmd = [*self.cmd, *map(str, args)]
        result = subprocess.run(cmd, cwd=self.out, capture_output=True, timeout=120)
        log = self.out / name
        document(log / "invocation.json", dict(argv=cmd, exit=result.returncode))
        for filename, raw in (("response.json", result.stdout), ("stderr.log", result.stderr)):
            with (log / filename).open("xb") as file:
                file.write(raw)
        need(result.returncode == expect, f"{name}: exit {result.returncode}, expected {expect}, see {log}")
        return json.loads(result.stdout)

    def discover(self, game, app, manifest, *, suffix=""):
        self.manifest = manifest
        self.args = ["--project", str(app / "project"), "--manifest-pin", manifest]
        info = self.call("discover-" + game + suffix, "discover", *self.args)
        need(info["buildId"] == manifest and info["desktop"]["manifestPinned"] and
             info["desktop"]["application"] == game.lower() and not info["hostBound"],
             f"Wrong preview project for {game}")
        need(info["sourceRevision"], f"Unresolved {game} sources. Use a volume with readable per-file USNs")
        self.module = info["desktop"]["host"]["moduleSha256"]
        return info

    def query(self, name, clip, release, status, reason=None, *, witness_pin=None, **limits):
        seq = release["latestSeq"]
        command = release["observation"]["decision"]["action"]
        folder = self.out / name
        capture = folder / "capture.json"
        request = folder / "request.json"
        digest = document(capture, clip)
        request_pin = document(request, dict(command=command, seq=seq, viewport="main", **limits))
        trusted = [] if witness_pin is None else ["--witness-pin", witness_pin]
        reply = self.call(name, "trace", *self.args, "--capture", capture, "--capture-pin", digest, *trusted,
                          "--request", request, expect=3 if status == UNKNOWN else 0)
        header = clip["start"]
        origin = dict(application=header["application"], version=header["version"])
        origin.update(header["discovery"])
        origin.update(header["identity"])
        need(reply["seq"] == seq and reply["commandName"] == command and reply["status"] == status
             and reply["replay"] is False and reply["manifestPin"] == self.manifest
             and reply["moduleSha256"] == self.module and reply["capturePin"] == digest
             and reply["agentSDK"]["installPin"] == self.agent_pin and reply["capturePinned"]
             and reply["origin"] == origin and reply["witnessPin"] == witness_pin
             and reply["manifestPinned"] and reply["hostBound"], f"{name}: wrong status or package, see {folder}")
        if reason is not None:
            need(reply["reason"] == reason, f"{name}: expected {reason}, got {reply['reason']}")
        if status != UNKNOWN:
            expected = ("execution", "down", "up", "hit", "action", "submitted", "presented", "readback")
            if status == YES:
                expected += ("accepted", "request", "feedback")
            need(all(reply["stages"][key] == YES for key in expected) and reply["stages"]["effect"] == status,
                 f"{name}: lost an action stage")
            if reason == "game_rejected":
                need(all(reply["stages"][k] == NO for k in ("accepted", "request")), "False success after refusal")
            else:
                source, business = clip["facts"][0], reply["business"]
                need(all(source[k] == business[k] for k in ("before", "after", "measure", "requestId", "target"))
                     and reply["witnessSha256"] == source["sha256"],
                     f"{name}: wrong business fact")
        self.reports[name] = dict(seq=seq, command=command, status=status, reason=reply["reason"], capturePin=digest,
                                  requestPin=request_pin, responsePin=pin((folder / "response.json").read_bytes()),
                                  witnessPin=witness_pin, witnessSha256=reply.get("witnessSha256"),
                                  request=reply.get("business", {}).get("requestId"), session=clip["start"]["session"])
        return reply

    def badge(self, log, frames, record, entries):
        up = frames["claim"]
        ledger = {when: witness(entries / when / "ledger/ledger.json", record[when]["ledger"])
                  for when in ("before", "after")}
        balances = {when: json.loads(b64decode(value["document64"], validate=True))["data"]["balance"]
                    for when, value in ledger.items()}
        before, settled = balances["before"], balances["after"]
        need(before == 0 and settled == record["balance"] == 1, "Wrong independently verified credit")
        paid, trusted = self.attest(log, up, "balance", before, settled, ledger["after"])
        # Distinct counterexample. The verified unclaimed ledger proves zero
        # only in this isolated fixture, never for the real post-claim book.
        zero, zero_pin = self.attest(log, up, "balance", before, before, ledger["before"], target=settled)
        need(zero_pin != trusted, "Contradictory balances shared a witness")
        clip = self.slice(log, up["number"] - 2, up["number"])
        clip["facts"] = [paid]
        disconnected = self.query("badge-disconnected", dict(clip, queries=[]), up, UNKNOWN, "query_original",
                                  witness_pin=trusted)
        need(disconnected["lookup"]["seq"] == up["latestSeq"] and disconnected["lookup"]["op"] == "query",
             "Disconnect allowed a new action")
        queried = self.query("badge-first-query", dict(clip, queries=clip["queries"][:1]), up, UNKNOWN,
                             "readback_failed", witness_pin=trusted)
        need(queried["captureEligible"] and queried["original"] == record["initial"], "No current-frame recovery")
        restored = self.query("badge", clip, up, YES, "confirmed", witness_pin=trusted)
        need(restored["sourceReceiptDigest"] == queried["sourceReceiptDigest"] and
             restored["receiptDigest"] == queried["receiptDigest"] and restored["original"] == record["initial"]
             and restored["supplement"] == record["supplement"], "Supplement replaced the original")
        after = self.slice(log, up["number"] - 2, frames["burst-4"]["number"])
        after["facts"] = clip["facts"]
        repeated = self.query("badge-after-expiry", after, up, YES, "confirmed", witness_pin=trusted)
        need(all(repeated[k] == restored[k] for k in ("sourceReceiptDigest", "receiptDigest", "supplement")),
             "Cached supplement or original receipt changed during feedback")
        missing = self.query("badge-no-ledger", dict(clip, facts=[]), up, UNKNOWN, "missing_or_ambiguous_fact")
        need(missing["stages"]["feedback"] == YES and missing["stages"]["effect"] == UNKNOWN,
             "Visible feedback was mistaken for credit")
        disputed = dict(clip, facts=[zero])
        refused = self.query("fixture-badge-zero-credit", disputed, up, NO, "false_success", witness_pin=zero_pin)
        need(refused["sourceReceiptDigest"] == restored["sourceReceiptDigest"],
             "Contradiction compared different source receipts")
        for reason, value in (("missing_document", None), ("invalid_document", "%%%"),
                              ("document_mismatch", ledger["before"]["document64"])):
            fragment = deepcopy(clip)
            if value is None:
                del fragment["facts"][0]["document64"]
            else:
                fragment["facts"][0]["document64"] = value
            self.query("fixture-badge-" + reason, fragment, up, UNKNOWN, reason, witness_pin=trusted)
        swapped = dict(clip, facts=[dict(paid, **ledger["before"])])
        self.query("fixture-badge-swapped-document", swapped, up, UNKNOWN, "witness_mismatch", witness_pin=trusted)
        self.query("fixture-badge-missing-witness", clip, up, UNKNOWN, "witness_pin_required")
        self.query("badge-limited-events", clip, up, UNKNOWN, "event_limit", witness_pin=trusted, maxEvents=1)
        self.query("badge-limited-bytes", clip, up, UNKNOWN, "byte_limit", witness_pin=trusted, maxBytes=64)

    def motion(self, log, frames, evidence, measure, previous, name, last):
        # The observer produced this document after checking the pixel samples,
        # displacement, exhaust and labels. Never infer landing from the word
        # on the button or from the game's immediate "launched" decision.
        points = {row["name"]: row for row in json.loads(b64decode(evidence["document64"], validate=True))}
        release, through = frames[name], frames[last]
        before, action, result = (points[key] for key in (previous, name, last))
        need(all(points[k]["session"] == log["start"]["session"] and points[k]["number"] == frames[k]["number"]
                 for k in (previous, name, last)) and before["number"] < action["number"] <= result["number"]
             and action["requestId"] == release["observation"]["decision"]["request"]
             and action["seq"] == release["latestSeq"] and action["measure"] == measure
             and before[measure] != action[measure] == result[measure], "Wrong independent trajectory")
        if measure == "launched":
            need(through["number"] > release["number"], "No independent flight displacement")
            if result["launched"]:
                need(result["altitude"] > action["altitude"] and result["exhaust"] > 0, "Never rose")
            else:
                need(action["altitude"] > 0 and points["late-zh"]["altitude"] > 0 and
                     points["late-zh"]["number"] < result["number"] and
                     result["altitude"] == 0 and result["exhaust"] == 0, "Landing not complete")
        return self.attest(log, release, measure, int(before[measure]), int(result[measure]), evidence, through)

    def route(self, log, frames, trajectory_pin):
        evidence = witness(self.out / "trajectory.json", trajectory_pin)
        cases = (
            ("chinese", "ground", "language-zh", "language-zh"),
            ("launched", "language-zh", "launch", "up-5"),
            ("chinese", "up-5", "language-en", "language-en"),
            ("launched", "language-en", "land", "settled"),
            ("chinese", "down-4", "late-zh", "late-zh"),
            ("launched", "settled", "relaunch", "again-5"),
        )
        ids = set()
        for measure, previous, name, last in cases:
            release, through = frames[name], frames[last]
            proof, trusted = self.motion(log, frames, evidence, measure, previous, name, last)
            need(proof["requestId"] not in ids, "Another action used this request")
            ids.add(proof["requestId"])
            clip = self.slice(log, release["number"] - 2, through["number"])
            clip["facts"] = [proof]
            self.query("port-" + name, clip, release, YES, "confirmed", witness_pin=trusted)
            if name == "relaunch":
                self.query("port-no-trajectory", dict(clip, facts=[]), release, UNKNOWN, "missing_or_ambiguous_fact")
            if name == "land":
                hidden = self.slice(log, release["number"] - 2, release["number"])
                self.query("port-label-only", hidden, release, UNKNOWN, "missing_or_ambiguous_fact")
                short = dict(hidden, facts=[dict(proof, through=release["number"])])
                self.query("fixture-port-short-landing", short, release, UNKNOWN, "witness_mismatch",
                           witness_pin=trusted)

    def limits(self, log, frames, witness_pin):
        evidence = witness(self.out / "limits.json", witness_pin)
        refused = frames["reject"]
        before = self.slice(log, refused["number"] - 2, refused["number"])
        self.query("port-denied", before, refused, NO, "game_rejected")
        release, through = frames["recovered"], frames["rising"]
        recovered, trusted = self.motion(log, frames, evidence, "launched", "reject", "recovered", "rising")
        valid = self.slice(log, release["number"] - 2, through["number"])
        valid["facts"] = [recovered]
        self.query("port-recovered", valid, release, YES, "confirmed", witness_pin=trusted)
        expired, oldest, missing = log["queries"]
        picture = frames["picture"]
        need(expired["reply"]["result"] == "expired" and expired["reply"]["reason"] == "frame" and
             oldest["reply"]["result"] == "ok" and oldest["latestSeq"] == picture["latestSeq"] + 31 and
             oldest["reply"]["receipt"] == picture["history"][-1]["receipt"] and
             missing["latestSeq"] == picture["latestSeq"] + 32 and missing["reply"]["reason"] == "history"
             and missing["reply"]["result"] == "expired", "Invalid history boundary")
        stale = self.slice(log, picture["number"] - 2, frames["later"]["number"])
        self.query("port-old-picture", stale, picture, UNKNOWN, "no_receipt")
        gone = self.slice(log, picture["number"] - 2, frames["wrap-32"]["number"])
        self.query("port-overwritten", gone, picture, UNKNOWN, "history_expired")
        fresh = frames["fresh"]
        changed, trusted = self.motion(log, frames, evidence, "chinese", "wrap-32", "fresh", "fresh")
        revived = self.slice(log, fresh["number"] - 2, fresh["number"])
        revived["facts"] = [changed]
        self.query("port-fresh-after-wrap", revived, fresh, YES, "confirmed", witness_pin=trusted)

    def readonly(self, log, frames):
        first, refused = log["queries"]
        need(first["reply"]["role"] == "read" and first["reply"]["receipt"]["readback"] == "failed" and
             refused["reply"]["result"] == "denied" and refused["reply"]["reason"] == "read_only",
             "Read role recovered a picture")
        clip = self.slice(log, 1, frames["picture"]["number"])
        gap = self.query("port-read-only", clip, frames["picture"], UNKNOWN, "no_receipt")
        need(not gap["captureEligible"], "Read role was granted capture")
