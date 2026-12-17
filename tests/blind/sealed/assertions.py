"""Independent oracle for the two relay stages. Never included in the author packet."""
import json
import struct
import zlib

CANARY = "HIDDEN_RELAY_ORACLE_5938"
HASHES = ("0xea410109a319a36a", "0x49edeac6d6d6772f")


def require(condition):
    if not condition:
        raise ValueError("malformed capture")


def decode(png):
    require(png[:8] == b"\x89PNG\r\n\x1a\n")
    offset = 8
    blocks = []
    for expected in (b"IHDR", b"IDAT", b"IEND"):
        size, tag = struct.unpack_from(">I4s", png, offset)
        payload = png[offset + 8:offset + 8 + size]
        offset += 12 + size
        require(tag == expected and zlib.crc32(tag + payload) == struct.unpack_from(">I", png, offset - 4)[0])
        blocks.append(payload)
    require(offset == len(png) and not blocks[2])
    require(blocks[0] == struct.pack(">IIBBBBB", 32, 16, 8, 6, 0, 0, 0))
    raw = zlib.decompress(blocks[1])
    require(len(raw) == 16 * 129 and not any(raw[::129]))
    return b"".join(raw[i + 1:i + 129] for i in range(0, len(raw), 129))


def pixel_oracle(score):
    def color(x, y):
        if 1 <= x <= score and 1 <= y < 5:
            return bytes((240, 180, 40, 255))
        if 2 <= x < 10 and 8 <= y < 14:
            return bytes((20, 160, 220, 255))
        return bytes((8, 12, 20, 255))
    return b"".join(color(x, y) for y in range(16) for x in range(32))


def evaluate(output, folder):
    snapshots = [json.loads(line[5:]) for line in output.splitlines() if line.startswith("SNAP ")]
    images = [line.split()[1:] for line in output.splitlines() if line.startswith("PNG ")]
    require(len(snapshots) == len(images) == 2)
    checks = {}
    for tick, (snap, capture, score) in enumerate(zip(snapshots, images, (3, 8)), 1):
        player, = snap["entities"]
        dom = snap["uiDom"]
        label, button = dom["elements"]
        task, frame, bound, epoch, hex_bytes = capture
        png = bytes.fromhex(hex_bytes)
        (folder / f"stage{tick}.png").write_bytes(png)
        checks[f"state{tick}"] = (
            snap["sessionId"] == "91" and snap["worldKey"] == "0x0000000000010001"
            and snap["tick"] == str(tick) and snap["seed"] == "123"
            and snap["stateHash"] == HASHES[tick - 1] and player["observed"] == {"score": score}
            and player["position2d"] == [8, 6] and player["aabb2d"] == [6, 4, 10, 8]
            and snap["input"] == dict(accepted=str(tick), consumed=str(tick), lastSequence=str(3 * tick),
                                      lastHit=None if tick == 1 else "hit")
            and all(snap["stats"][key] is None for key in ("drawCalls", "cpuFrameMs", "scriptHeapBytes")))
        checks[f"layout{tick}"] = (
            dom["metricsRevision"] == "3" and dom["layoutRevision"] == str(tick * 2 + 1)
            and dom["viewport"] == [32, 16] and not dom["overflowElements"]
            and label["id"] == "score" and label["visible"] and label["text"] == str(score)
            and button["id"] == "hit" and button["visible"] and button["clickable"]
            and button["rect"] == [2, 8, 8, 6])
        checks[f"pixels{tick}"] = (
            (task, frame, bound, epoch) == (str(tick * 6), str(tick), snap["tick"], "5")
            and decode(png) == pixel_oracle(score))
    return checks

