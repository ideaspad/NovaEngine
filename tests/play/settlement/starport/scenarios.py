"""Operations only. The game and the session observer do not supply this table."""


def plan():
    steps = []

    def emit(label, action="idle", ms=0, receipt="accept", rule=None):
        steps.append(dict(name=f"{case}/{label}", action=action, ms=ms, receipt=receipt, requireSwitch=rule))

    for case in ("free", "reverse", "late", "same", "fail-submit", "fail-present",
                 "switch-submit", "switch-present", "no-switch", "abandoned", "reopen"):
        emit("open", "open", rule=case != "free")
        if case == "reopen":
            emit("arm", "lift")
            emit("cancel", "land")  # Both at height zero. The ship has not left the ground.
        emit("first", "lift", 100)
        for tick in range(4):
            emit(f"climb-{tick}", ms=100)
        emit("air-language", "switch")
        emit("descent", "land", 100)
        emit("descending-language", "switch", 100)
        emit("lower", ms=100)
        emit("near", ms=100)  # Exactly four effective 100 ms steps since pressing LAND.
        if case == "reverse":
            emit("reverse", "lift")
            emit("rising", ms=100)
            continue
        if case == "late":
            emit("late-language", "switch")
        if case.startswith("fail-"):
            emit("unconfirmed", ms=100, receipt=case)
            emit("touchdown", "switch" if case == "fail-present" else "idle")
        else:
            emit("touchdown", "switch" if case in ("same", "abandoned") else "idle", 100)
        if case == "same":
            emit("old-switch", "stale")
        emit("immediate", "lift", 100)
        if case in ("free", "fail-present", "reopen"):
            continue
        if case == "late":
            emit("pause", "resume", 8000)
            emit("post-resume", "lift")
        if case.startswith("switch-") or case == "abandoned":
            failure = "fail-submit" if case == "switch-submit" else "fail-present"
            emit("switch-accepted", "switch", receipt=failure)
            if case == "abandoned":
                continue  # Reopen with the same English ground pose, but a new instance.
            emit("still-hidden", receipt="fail-present")
            if case == "switch-present":
                emit("shown-again", "resume", 8000)
            else:
                emit("shown-again")
        else:
            if case == "no-switch":
                emit("no-input", receipt="fail-present")
                emit("just-redraw")
                emit("still-blocked", "lift")
            emit("ground-language", "remember" if case == "late" else "switch")
        emit("fresh", "lift", 100)
        emit("second-ground", "land", 100)
        emit("third", "lift", 100)
    return steps
