"""Recovery scripts use injected failures. Only successful hidden draws have pixels."""
from hashlib import sha256
import json
from pathlib import Path
import stat


# Input order after removing edit and queue markers. Output states are initial,
# pressed, hover, grant at birth, new game, stale F6 and failed F5 respectively.
CASES = {
    "startup": ("LlFRrTE", "I"),
    "escape": ("FE", ""),
    "close": ("C", ""),
    "leave-on-retry": ("E", ""),
    "non-retryable": ("", ""),
    "device-error": ("", ""),
    "wrong-submit": ("", ""),
    "wrong-count": ("", ""),
    "wrong-readback": ("", ""),
    "wrong-minimized": ("", ""),
    "strict-hidden": ("", ""),
    "strict-hidden-f6": ("", ""),
    "cancel-press": ("LlFlE", "IPIH"),
    "single-grant": ("LlRrTFLlE", "IPG"),
    "restart": ("LlFRrE", "IPGN"),
    "stale-candidate": ("LlFE", "IPGS"),
    "failed-f5": ("LlPE", "IPGF"),
    "late-f6": ("FRrE", "IN"),
    "late-open": ("LlE", "I"),
    "late-click": ("LlRrE", "IPG"),
    "fresh-click": ("RrLlE", "IPG"),
    "cancel-f6": ("FE", "I"),
    "closing-after-publish": ("FC", "IN"),
    "fatal-f6": ("F", "I"),
}
MESSAGES = {"L": (513, 224, 262, 0), "R": (513, 704, 262, 0),
            "l": (514, 224, 262, 0), "r": (514, 704, 262, 0), "C": (16, 0, 0, 0),
            **{k: (256, 0, 0, v) for k, v in zip("FPTE", (117, 116, 82, 27))}}
FLAGS = dict(Submitted=1, Readback=1, Presented=1, Status=0, Mount=0, DrawCalls=49)
IDS = {"Device", "Texture", "Epoch", "Vendor", "Adapter"}

# Same Windows A artwork and zh-CN rasterizer as the F6 and C# exercises.
# Reopen initial/restored supply I/N, sequence leftDown/leftEnd supply the
# left card. G adds 12 coincident 21-pixel stars at (224,262), S replaces
# its message with reopen vfxBad. H pins only the independent left-card
# raster (the rest must equal I). F excludes up to 12 x 21 sparkle pixels.
REFERENCE = {
    "I": (9403, "6d6b5e8f13db47fa4f6cd655b4f899a41b9ee1ee2ec9aec6d65b0f4a3fdf4d06"),
    "P": (9459, "bd62a27f522e26c32633d39fef33fe0a332bd6d40544dbceee3f190ac2b65faa"),
    "G": (9430, "0925b92c8592437705b682d8d67fb7b4d15a789fa13f9654ccd4ad7020cbc9aa"),
    "N": (9235, "6f33fd7cf3a7477b4cc194bbe0dd4410f5e4413bec0ee9af7659e98132b056c4"),
    "S": (9406, "f61ba469bd0d1bf9a117414dd13b0ea1c33929cd2eddb2d6b090c6ba2f8bd080"),
    "H": (9409, "b932051b80e985fd2cc2c462c0a59e9de5227014075b13089cb0565e6032d5a5"),
    "F": (9359, "ef8fbce6ba8b214f9e490b2cc89f934100964092a5e6221b58319c0df8a8bcf1"),
}


def require(ok, label):
    if not ok:
        raise ValueError(label)


def unique(pairs):
    obj = dict(pairs)
    require(len(obj) == len(pairs), "duplicate JSON key")
    return obj


def check_trace(name, doc, keys, views):
    require(type(doc) is dict and doc.keys() == {"inputs", "frames"}, name)
    for tag, steps in (("inputs", keys), ("frames", views)):
        rows = doc[tag]
        require(type(rows) is list and len(rows) == len(steps), f"{name} {tag}")
        for i, (step, row) in enumerate(zip(steps, rows), 1):
            label = f"{name} {tag} {i}"
            require(type(row) is dict and all(type(n) is int for n in row.values()), label)
            if tag == "inputs":
                m, x, y, k = MESSAGES[step]
                require(row == dict(Message=m, X=x, Y=y, Key=k, Serial=i, Injected=1), label)
                continue
            wide = {"Device", "Texture", "Epoch", "Completion"}
            require(row.keys() == IDS | FLAGS.keys() | {"Frame", "Completion", "Records", "BeginQpc", "EndQpc"}
                    and all(row[k] == n for k, n in FLAGS.items()) and row["Frame"] == i
                    and all(0 < row[k] < 1 << (64 if k in wide else 32) for k in IDS | wide)
                    and 0 < row["BeginQpc"] < row["EndQpc"] < 1 << 63, label)
            extra = row["Records"] - REFERENCE[step][0]
            require(0 <= extra <= (252 if step == "F" else 0), label + " records")
            if i > 1:
                prev = rows[i-2]
                require(all(prev[k] == row[k] for k in IDS) and prev["Completion"] < row["Completion"]
                        and prev["EndQpc"] <= row["BeginQpc"], label + " ordering")


def check_image(state, data, previous, records, label):
    require(len(data) == 960 * 540 * 4, label + " RGBA length")
    if state == "H":
        # Only the left card can change after the cancelled press is released.
        left = bytearray()
        for y in range(540):
            i = y * 960 * 4
            start, end = (i + 110*4, i + 370*4) if 96 <= y < 368 else (i, i)
            require(data[i:start] == previous[i:start] and data[end:i+3840] == previous[end:i+3840], label)
            left.extend(data[start:end])
        data = left
    elif state == "F":
        # F5 uses real elapsed time. Compare to the granted card without stars.
        # Its original 21 covered texels come from the C# exercise's leftEnd.
        # The F5 error glyph alpha is uniquely recovered from the prior broken
        # frame (cream over the known sky), then blended with the grant's mint.
        clean = bytearray(previous)
        colors = dict(b="183453ff", s="d93468ff", h="e4767dff")  # button, shadow, highlight
        for y, row in enumerate(("b", "b", "h", "shb", "sssssshbb", "sss", "s", "s", "s"), 258):
            for x, key in enumerate(row, 224 - len(row)//2):
                i = (y*960 + x)*4
                clean[i:i+4] = bytes.fromhex(colors[key])
        changed = 0
        normalized = bytearray(data)
        for y in range(242, 294):
            for i in range((y*960+184)*4, (y*960+264)*4, 4):
                if data[i:i+4] != clean[i:i+4]:
                    require(data[i+3] == 255 and data[i] >= clean[i], label + " spark")
                    changed += 1
                    normalized[i:i+4] = clean[i:i+4]
        extra = records - REFERENCE["F"][0]
        require(changed <= extra and (changed or not extra), label + " spark count")
        data = normalized
    require(sha256(data).hexdigest() == REFERENCE[state][1], label + " image")


def verify(root: Path) -> dict:
    """Inspect exactly the JSON logs and successful RGBA8 readbacks."""
    files = {name + ".json" for name in CASES}
    files.update(f"{name}-{i}.rgba" for name, (_, views) in CASES.items() for i in range(1, len(views)+1))
    require({p.name for p in root.iterdir()} == files, "unexpected recovery inventory")
    for file in files:
        info = (root / file).lstat()
        reparse = getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
        require(stat.S_ISREG(info.st_mode) and not reparse and info.st_size <= 960*540*4, file)
    devices = set()
    adapter = None
    last = 0
    digest = sha256()
    for name, (keys, views) in CASES.items():
        doc = json.loads((root / (name + ".json")).read_text(encoding="utf-8"), object_pairs_hook=unique)
        check_trace(name, doc, keys, views)
        previous = None
        for state, row in zip(views, doc["frames"]):
            if previous is None:
                require(row["Device"] not in devices, name + " reused device")
                devices.add(row["Device"])
            adapter = adapter or (row["Vendor"], row["Adapter"])
            require(adapter == (row["Vendor"], row["Adapter"]) and row["BeginQpc"] >= last, name)
            last = row["EndQpc"]
            path = root / f"{name}-{row['Frame']}.rgba"
            data = path.read_bytes()
            check_image(state, data, previous, row["Records"], path.name)
            previous = data
            digest.update(data)
    return dict(cases=len(CASES), inputs=sum(len(k) for k, _ in CASES.values()),
                frames=len(files)-len(CASES), devices=len(devices), vendor=adapter[0],
                adapter=adapter[1], rgbaSha256=digest.hexdigest())
