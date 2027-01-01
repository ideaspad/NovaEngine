"""CPU-only protocol fixtures. No host, account, flight, presentation or input is driven."""
from copy import deepcopy


def scenario(game, *, failed=False, versions=None):
    """A small independent action and read-only fact for each game's negative tests."""
    if game == "Starfall":
        command, bounds, point = "claim", [0, 0, 960, 540], [520, 405]
        target = dict(requestId="award-9", subject="player7/event4", measure="badgeCount")
        before, after = 0, 1
    elif game == "Starport":
        command, bounds, point = "launch", [0, 0, 1080, 1800], [810, 1530]
        target = dict(requestId="flight-17", subject="round-3", measure="movement")
        before, after = "grounded", "ascending"
    else:
        raise ValueError(game)
    versions = versions or dict(sdkId="1" * 64, buildId="2" * 64, contentRevision="3" * 64,
                                sourceRevision="4" * 64, client={"SceneClient.dll": "5" * 64})
    host = dict(kind="managed", assembly="SceneClient.dll", sha256=versions["client"]["SceneClient.dll"],
                presentation="device")
    identity = dict(session=("a" if game == "Starfall" else "b") * 32, runtimeId=13, generation=2,
                    mountGeneration=3, buildId=versions["buildId"], contentRevision=versions["contentRevision"])
    instance = dict(world="world-1", load="load-6", object="button", objectGeneration=4)
    widget = dict(instance="i1", controlGeneration=7)
    draw = dict(**widget, objectGeneration=4, input="target", opacity=1, clips=[bounds],
                transform=[1, 0, 0, 1, point[0] - 40, point[1] - 20], rect=[0, 0, 80, 40])
    stamps = [dict(frame=f, submission=f + 10, present=f + 20) for f in (8, 9, 10)]
    frames = [dict(**s, viewport="main", bounds=bounds, presented=True, submitted=True, surfaceGeneration=6,
                   draws=[deepcopy(draw)]) for s in stamps]
    versions_pair = dict(sdkId=versions["sdkId"], sourceRevision=versions["sourceRevision"])
    observation = dict(schema="nova.session.v1", **identity, **versions_pair, host=host,
                       instancesComplete=True, instances=[dict(id="i1", **instance, alive=True)], frames=frames)
    edge = dict(**instance, **widget, point=point, pointer=1, surfaceGeneration=6)
    events = [
        dict(id=80, tick=10, kind="down", **stamps[0], **edge),
        dict(id=81, tick=11, kind="up", capture=80, **stamps[1], **edge),
        dict(id=82, tick=11, kind="action", name=command, instance="i1", release=81),
        dict(id=83, tick=11, kind="decision", accepted=True, action=82),
        dict(id=84, tick=12, kind="request", decision=83, deadline=18, target=after, **target),
        dict(id=85, tick=14, kind="result", reported=True, **target),
        dict(id=86, tick=14, kind="feedback", result=85, requestId=target["requestId"], **stamps[2]),
    ]
    fact = dict(result=85, **target, before=before, after=after, versionBefore=3, versionAfter=4)
    receipt = dict(**stamps[2], session=identity["session"], id=13, runtimeGeneration=2, mount=3,
                   build=identity["buildId"], revision=identity["contentRevision"], applicationBuild="6" * 64,
                   gameFrames=10, version=3, records=7, tags=[33], width=bounds[2], height=bounds[3],
                   device=1, target=7, targetGeneration=1, viewport=1, epoch=1, value=70, redrawn=False,
                   readback="failed" if failed else "available", reason="capacity" if failed else None,
                   file=None if failed else "10.rgba")
    request = dict(seq=12, command=command, viewport="main")
    state = dict(outcome=dict(**request, **versions_pair, viewportId=1, events=events, facts=[fact]))
    reply = dict(protocol=2, **identity, role="control", seq=12, op="execute", result="ok", reason="none",
                 phase="done", execution="applied", command=command, business="known", state=state,
                 receipt=receipt, capture=None)
    return observation, request, dict(schema="nova.outcome.events.v1", latestSeq=12,
                                      supportsCapture=True, faulted=False, rows=[reply])


def supplement(observation, evidence):
    """A second device receipt for the same submitted state, preserving the initial failure."""
    original = evidence["rows"][0]
    frame = dict(original["receipt"], present=31, value=71, redrawn=True,
                 readback="available", reason=None, file="10.rgba")
    evidence["rows"].append(dict(deepcopy(original), op="capture", capture=frame))
    observation["frames"].append(dict(deepcopy(observation["frames"][-1]), present=31))


def reject(evidence):
    record = evidence["rows"][0]["state"]["outcome"]
    del record["events"][4:]
    record["events"][3]["accepted"] = False
    record["facts"].clear()
