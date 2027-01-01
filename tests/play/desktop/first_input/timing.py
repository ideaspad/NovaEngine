"""First input against a held health.lock. All event clocks here use monotonic/QPC seconds."""
from datetime import datetime

RELEASE = .94


def require(test, reason):
    if not test:
        raise ValueError(reason)


def assess(trace, meter, state, seen):
    """After the original player, route and detailed frame reviews have passed."""
    health = trace["health"]
    rows, hz = meter["rows"], meter["frequency"]
    first, second = rows[:2]
    game = health["application"]
    require(game in ("starfall", "starport") and state["pid"] == trace["pid"] == health["pid"] == meter["pid"]
            and state["hwnd"] == trace["hwnd"] and trace["readyKind"] == "foreground-geometry"
            and state["slot"] == (0 if health["version"] == "A" else 1), "wrong player or slot")
    start, end = state["releaseBegin"], state["releaseEnd"]
    require(state["error"] == 32 and state["acquired"] <= trace["start"] < trace["windowAt"]
            and trace["windowAt"] == state["windowAt"] <= trace["ready"] < start
            and trace["windowAt"] + RELEASE <= start <= end <= trace["windowAt"] + 1
            and end <= state["pollBegin"]
            <= state["healthObserved"] <= trace["closeTime"], "wrong lock or receipt order")
    require(first["Surface"] <= first["Presented"] <= first["End"] < second["Surface"]
            and second["Surface"] / hz < start and first["Completion"] == health["submission"]
            and .25 <= start - first["Presented"] / hz <= .9, "missing presentation within hold")
    require(datetime.fromisoformat(health["confirmUtc"]) <= datetime.fromisoformat(state["releaseUtc"]),
            "confirmation after lock")
    steps = {r["name"]: r for r in trace["steps"]}
    initial, tap = ("hangar", "launch") if game == "starfall" else ("ground", "zh")
    intro = steps[seen[initial]["name"]]
    result = steps[seen["response"]["name"]]
    down, up = steps[tap + "-down"], steps[tap + "-up"]
    require(seen["first"] == intro["time"] and seen["feedback"] == result["time"]
            and first["Surface"] / hz <= intro["pixelStart"] <= intro["observedNs"] / 1e9
            <= intro["time"] <= intro["buffered"] <= down["start"] <= down["time"] <= up["start"]
            <= up["time"] <= result["pixelStart"] <= result["observedNs"] / 1e9
            <= result["time"] <= result["buffered"] < start and first["End"] / hz < down["start"],
            "initial picture, input or feedback outside hold")
    down_index, up_index = (edge["FrameIndex"] for edge in meter["edges"][:2])
    require(0 < down_index <= up_index < len(rows) and meter["edges"][0]["Down"] is True
            and meter["edges"][1]["Down"] is False and down["start"] <= rows[down_index]["Start"] / hz
            and up["start"] <= rows[up_index]["Start"] / hz and rows[up_index]["Surface"] / hz < start,
            "input not submitted while held")
    witness = state["witnesses"]
    names = [s["name"] for s in trace["steps"] if s["name"].startswith("response-")]
    require([w["name"] for w in witness] == names and names[-1] == result["name"], "missing slot observation")
    previous = up["time"]
    for item in witness:
        sample = steps[item["name"]]
        require(previous <= sample["start"] <= sample["buffered"] <= item["checked"] < start
                and item["absent"] is True and item["foreground"] == trace["hwnd"]
                and item["pid"] == trace["pid"], "receipt appeared or focus lost before feedback")
        previous = item["checked"]

    def ns(seconds):
        return round(seconds * 1e9)

    return dict(holdAfterWindowNs=ns(start - state["windowAt"]),
                holdAfterPresentedNs=ns(start - first["Presented"] / hz),
                initialAfterSurfaceNs=ns(intro["time"] - first["Surface"] / hz),
                feedbackAfterInputNs=ns(result["time"] - down["start"]),
                feedbackAfterUpNs=ns(result["time"] - up["time"]),
                feedbackBeforeUnlockNs=ns(start - result["time"]),
                observedHealthAfterUnlockNs=ns(state["healthObserved"] - end),
                downCompletion=rows[down_index]["Completion"], upCompletion=rows[up_index]["Completion"],
                laterSurfaces=sum(r["Surface"] / hz < start for r in rows[1:]),
                initialPin=intro["sha256"], feedbackPin=result["sha256"])
