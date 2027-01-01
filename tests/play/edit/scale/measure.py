"""Run both real readers against exactly the same bytes, with cold controls."""
import json
import os
from time import perf_counter

from cases import EXTRA, check, digest, encode, pointer


def python_sample(session, game, cold):
    previous = session.graph
    fault = None
    start = perf_counter()
    if cold and previous is not None:
        session.clear_index()
    try:
        session.refresh(game.guid)
    except ValueError as exc:
        fault = dict(code=exc.code, file=exc.file, path=pointer(exc.path), offset=exc.offset)
        check(previous is not None and previous is session.graph, "failed refresh lost the Python graph")
    value = session.graph.resolve(game.guid, ["16"], "9", "11", game.field)
    source = dict(file=value.location.file, path=pointer(value.location.path), layer=value.layer,
                  runtime=value.runtime, typeGuid=value.type_guid, stableId=value.stable_id, chain=list(value.chain))
    return dict(pid=os.getpid(), ms=1000 * (perf_counter() - start), stats=session.stats,
                source=source, fault=fault, digest=digest(session.inputs))


def counters(fixture, step, stats):
    label, cold, _, bad = step
    reads, parsed = stats["readFiles"], stats["parsedFiles"]
    check(stats["readCount"] == len(reads) > 0, f"incorrect read count at {label}")
    check(stats["parsedCount"] == len(parsed) > 0, f"incorrect definition count at {label}")
    check(stats["inventoryCount"] >= len(fixture.sizes), f"incomplete inventory at {label}")
    check(stats["bytesRead"] == sum(fixture.sizes[name] for name in reads), f"byte count at {label}")
    definitions = {name for name in fixture.sizes if name.startswith("Assets/")}
    decoded = set(parsed)
    check(decoded <= definitions, f"non-definition counted as a parse at {label}")
    if cold or label in ("move", "bad-edge"):
        check(stats["mode"] == "full", f"validation scope did not expand at {label}")
        if not bad or label == "bad-edge":
            check(decoded == definitions, f"full reader skipped definitions at {label}")
    if label in ("edit", "edit-moved"):
        check(stats["mode"] == "incremental", f"ordinary edit reopened the project at {label}")
        check(fixture.prefab in decoded and fixture.prefab in reads, f"missed changed source at {label}")
        check(decoded <= {fixture.scene, fixture.prefab}, f"unrelated definitions parsed at {label}")
    return dict(mode=stats["mode"], inventory=stats["inventoryCount"], reads=len(reads), uniqueReads=len(set(reads)),
                bytes=stats["bytesRead"], parsed=len(parsed), uniqueParsed=len(decoded),
                unrelatedReads=sum(path.startswith(EXTRA) for path in reads),
                unrelatedParsed=sum(path.startswith(EXTRA) for path in parsed))


def verify(fixture, step, row, previous):
    label, cold, expected, bad = step
    game = fixture.game
    source = dict(file=fixture.prefab, path=pointer(game.field_path), layer="field", runtime=expected,
                  typeGuid="f" + game.prefix + "000000000001", stableId="1",
                  chain=[game.guid, game.guid[:-1] + "2"])
    summary = dict(step=label, source=source, input=row["input"])
    revision = previous["csharp"]["digest"] if bad else row["input"]
    check(row["python"]["fault"] == row["csharp"]["fault"], f"reader diagnostics diverged at {label}")
    for language in ("python", "csharp"):
        sample = row[language]
        check(sample["digest"] == revision, f"{language} published wrong revision at {label}")
        check(sample["source"] == source, f"{language} source mismatch at {label}: {sample['source']}")
        fault = sample["fault"]
        actual = (fault["code"], fault["file"], fault["path"]) if fault else None
        check(actual == bad, f"{language} expected {bad}, got {fault} at {label}")
        if cold and previous is not None:
            check(row["input"] == previous["input"], "cold control used different bytes")
            check(previous[language]["fault"] == fault, f"{language} error changed on full check at {label}")
            check(previous[language]["source"] == sample["source"], f"{language} cold source mismatch")
        summary[language] = counters(fixture, step, sample["stats"])
        if fault:
            summary[language]["fault"] = fault
    managed = row["csharp"]
    check(managed["value"] == expected, f"live component stale at {label}")
    check(managed["deltaX"] == (expected / 2 if game.name == "starfall" else 0),
          f"first logical step mismatch at {label}")
    summary.update(frame=managed["frame"], deltaX=managed["deltaX"], liveValue=managed["value"])
    return summary


def measure(fixture, count, worker, trace):
    from nova_baker.incremental import SourceSession
    session = SourceSession(fixture.root)
    result, previous = [], None
    for number, step in enumerate(fixture.steps(), 1):
        label, cold, _, _ = step
        worker.stdin.write("cold\n" if cold else "warm\n")
        worker.stdin.flush()
        line = worker.stdout.readline()
        check(line, f"C# probe exited during {label}, see worker.log")
        row = dict(game=fixture.game.name, unrelated=count, step=label, input=digest(fixture.hashes),
                   csharp=json.loads(line), python=python_sample(session, fixture.game, cold))
        trace.write(encode(row) + b"\n")
        check(row["csharp"]["frame"] == number and row["csharp"]["pid"] == worker.pid,
              "managed worker restarted or skipped a frame")
        result.append(verify(fixture, step, row, previous))
        previous = row
    return dict(game=fixture.game.name, unrelated=count, pid=worker.pid, samples=result)
