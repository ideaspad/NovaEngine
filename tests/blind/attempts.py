"""Offline submissions. Only the public packet is passed to this process."""
import json
from pathlib import Path
import re

doc = Path("DAS_GAME_API.md").read_text(encoding="utf-8")
brief = Path("brief.md").read_text(encoding="utf-8")
if "Relay counter" not in brief:
    raise ValueError("unexpected task")
template = re.search(r"```das\n(.*?)```", doc, re.S)[1]
rml = re.search(r"<rml>.*?</rml>", doc)[0]


def attempt(first=3, second=5, left=2, stale=False):
    return [template.replace("* 1", f"* {first}"),
            rml.replace("{{score}}", "0") if stale else rml,
            f"#hit {{ left: {left}px; }}", template.replace("* 1", f"* {second}")]


print(json.dumps([attempt(first="true"), attempt(), attempt(second=3),
                  attempt(stale=True), attempt(left=29), attempt(), None]))

