"""C26 independent Web observations. This collector grants no approval."""
import hashlib
import json
import math
from pathlib import Path
import re
import shutil


def require(ok, message):
    if not ok:
        raise ValueError(message)


def unique_fields(pairs):
    require(len(pairs) == len(dict(pairs)), "duplicate review field")
    return dict(pairs)


def load(path):
    return json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique_fields)


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def local(root, name):
    path = root / name
    require(path.resolve() == path and path.is_file() and path.stat().st_size > 0,
            f"missing, redirected or empty review input: {name}")
    return path


def observations(data):
    # Preserve negative deltas and actual zeroes. A label or a verdict is never a sample.
    return (isinstance(data, dict) and data
            and all(key.strip() and isinstance(series, list) and series
                    and all(type(v) is int or type(v) is float and math.isfinite(v) for v in series)
                    for key, series in data.items()))


def inspect_packet(root, identity, required):
    receipt = local(root, "receipt.json")
    packet = load(receipt)
    require(set(packet) == {*identity, "schema", "producer", "reviewer", "sources"}
            and packet["schema"] == "nova-web-review/1"
            and all(packet[k] == value for k, value in identity.items()), "unexpected receipt or mixed identity")
    people = [packet[k] for k in ("producer", "reviewer")]
    require(all(isinstance(person, str) and person.strip() for person in people)
            and len({person.strip().casefold() for person in people}) == 2, "distinct reviewers required")
    sources = packet["sources"]
    require(isinstance(sources, list) and len(sources) == len(required), "incomplete evidence inventory")
    files = {"receipt.json": digest(receipt)}
    records = []
    remaining = set(required)
    for expected in sources:
        require(isinstance(expected, str) and re.fullmatch("[0-9a-f]{64}", expected), "invalid source digest")
        name = expected + ".json"
        path = local(root, name)
        require(digest(path) == expected, "source digest mismatch")
        data = load(path)
        require(set(data) == {*identity, "metric", "host", "samples"}
                and all(data[k] == value for k, value in identity.items()), "mixed measurement identity")
        key = (data["host"], data["metric"])
        require(key in remaining and observations(data["samples"]), f"invalid or duplicate observation: {key}")
        remaining.remove(key)
        files[name] = expected
        records.append(dict(host=key[0], metric=key[1], source_sha256=expected,
                            sample_counts={k: len(v) for k, v in data["samples"].items()}))
    require(not remaining, "missing review evidence")
    return dict(**identity, producer=people[0], reviewer=people[1], observations=records,
                files=files, scope="Web observations only", review_state="pending_independent_approval",
                product_release_gate="blocked", releaseAccepted=False, n04Accepted=False)


def collect(archive, summary, required, artifact, source, destination=None):
    """Attach to an already verified engineering batch, never modify the batch."""
    archive, source = Path(archive).resolve(), Path(source).resolve()
    require(summary["tier"] in ("release", "all"), "full engineering batch required")
    artifact = Path(artifact)
    require(artifact.is_file() and artifact.stat().st_size > 0, "actual Web artifact required")
    identity = dict(revision=summary["revision"], batch_id=summary["batch_id"],
                    budget_audit_sha256=digest(local(archive, "budget_audit.json")),
                    artifact_sha256=digest(artifact))
    result = inspect_packet(source, identity, required)
    if destination is not None:
        destination = Path(destination).resolve()
        repo = Path(__file__).resolve().parents[2]
        if (repo.parent / ".git").exists():
            repo = repo.parent
        require(not any(destination.is_relative_to(p) for p in (archive, source, repo)),
                "detached review output required")
        destination.mkdir(parents=True, exist_ok=False)
        for name in result["files"]:
            with local(source, name).open("rb") as src, (destination / name).open("xb") as dst:
                shutil.copyfileobj(src, dst)
        require(inspect_packet(destination, identity, required) == result, "changed during collection")
        with (destination / "review.json").open("x", encoding="utf-8") as f:
            json.dump(result, f, indent=2, ensure_ascii=False, allow_nan=False)
        source = destination
    checked = load(local(source, "review.json"))
    require(json.dumps(checked, sort_keys=True) == json.dumps(result, sort_keys=True),
            "review summary differs from recomputed evidence")
    return result
