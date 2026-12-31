"""RFFLOW-01. Trace the observed image to an individual Scene placement.

The capture driver supplies the current frame and raw device bytes on every
call. Tickets bind those inputs, not wall-clock liveness or permission to write
the project. Only propose creates files, in a new external candidate directory.
"""
from copy import deepcopy
from hashlib import sha256
import json
import math
from pathlib import Path
import stat
import sys
from uuid import UUID

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "tools" / p) for p in ("asset_baker", "binding_generator")]
try:
    from nova_baker.asset_impact import ImpactError, analyze_source
    from nova_baker.placement_patch import PatchError, plan_patch, verify_patch
    from nova_baker.atlas import texture
    from nova_baker.registry import Asset, CookError
finally:
    del sys.path[:2]


POINT = (680, 258)
SCENE = "assets/scene.json"
PANEL = "assets/panel.json"
UI = "c300000000000024"
CHAIN = ["c300000000000021", "c300000000000022", "c300000000000023"]
FIELD = dict(rootGuid=CHAIN[0], node="9", component="11", typeGuid="d100000000000001",
             stableId="2", field="opacity")
OLD = dict(effective=1, overrideExists=False)


class EditError(ValueError):
    def __init__(self, code, detail):
        self.code, self.detail = code, str(detail)
        super().__init__(f"{code}: {detail}")


def _require(ok, code, detail):
    if not ok:
        raise EditError(code, detail)


def _one(rows, label):
    found = list(rows)
    _require(len(found) == 1, "ambiguous", label)
    return found[0]


def _positive(n):
    return type(n) is int and n > 0


def _canonical(value):
    return json.dumps(value, sort_keys=True, ensure_ascii=False, separators=(",", ":"), allow_nan=False).encode()


def _pin(value):
    return sha256(_canonical(value)).hexdigest()


def _revision(hashes):
    digest = sha256()
    for path in sorted(hashes, key=lambda s: s.encode("utf-16be")):
        digest.update(path.encode() + b"\0" + bytes.fromhex(hashes[path]))
    return digest.hexdigest()


def _hashes(files):
    return {p: sha256(data).hexdigest() for p, data in files.items()}


def _plain(path):
    info = path.lstat()
    _require(not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
             and (stat.S_ISDIR(info.st_mode) or stat.S_ISREG(info.st_mode) and info.st_nlink == 1),
             "unsafe_path", path)
    return stat.S_ISDIR(info.st_mode)


def _files(directory):
    directory = Path(directory)
    _require(_plain(directory), "unsafe_path", directory)
    files = {}
    stack = [directory]
    while stack:
        for path in sorted(stack.pop().iterdir()):
            if _plain(path):
                stack.append(path)
            else:
                files[path.relative_to(directory).as_posix()] = path.read_bytes()
    return files


def _check_frame(frame, rgba, point):
    _require(frame["mode"] == "source" and type(frame["schema"]) is int and frame["schema"] == 1,
             "not_source", "requires the development capture")
    if frame["fault"] is not None:
        raise EditError("faulted_frame", _canonical(frame["fault"]).decode())
    seq = frame["sequence"]
    _require(_positive(seq) and _positive(frame["pid"]) and UUID(frame["session"]).int > 0
             and frame["file"] == frame["name"] + ".rgba", "invalid_frame", "identity")
    _require(tuple(point) == POINT and all(type(n) is int for n in point), "wrong_point", point)
    width, height = frame["width"], frame["height"]
    _require((width, height) == (960, 540) and type(rgba) is bytes and len(rgba) == width * height * 4
             and sha256(rgba).hexdigest() == frame["sha256"], "invalid_image", frame["file"])
    view, receipt = frame["view"], frame["receipt"]
    _require(_positive(view["version"]) and _positive(view["submission"])
             and view["version"] == view["submission"] == receipt["frame"] == seq
             and all(_positive(receipt[k]) for k in ("frame", "device", "epoch", "completion",
                                                        "texture", "drawCalls", "beginQpc"))
             and receipt["endQpc"] >= receipt["beginQpc"] and receipt["records"] == len(view["quads"])
             and all(type(receipt[k]) is int and receipt[k] == 0 for k in ("mount", "status"))
             and all(type(receipt[k]) is int and receipt[k] == 1 for k in ("submitted", "readback", "presented")),
             "invalid_frame", "unconfirmed display submission")
    offset = 4 * (point[1] * width + point[0])
    return list(rgba[offset:offset + 4])


def _bindings(files, frame, hashes):
    game, view = frame["game"], frame["view"]
    _require(_positive(game["world"]) and _positive(game["scene"])
             and all(type(game[k]) is int and game[k] == 0 for k in ("requests", "grants", "bursts")),
             "invalid_game", "expected the unclaimed pair")
    rows, origins = view["rows"], view["origins"]
    # Component numbers are scoped by their owning GameObject.
    _require(len(view["bindings"]) == 2 and len(rows) == len(origins)
             and game["left"]["instance"] != game["right"]["instance"],
             "ambiguous", "expected two distinct instances")
    panel = json.loads(files[PANEL])
    _require(panel["guid"] == UI, "wrong_root", PANEL)
    by_row = {}
    for side, placement in (("left", "16"), ("right", "17")):
        card = game[side]
        binding = _one((b for b in view["bindings"] if b["instance"] == card["instance"]), side)
        address = binding["address"]
        _require(_positive(card["instance"]) and _positive(card["componentInstance"]) and _positive(binding["instance"])
                 and address == dict(FIELD, placements=[placement, "4"])
                 and all(card[k] == address[k] for k in ("node", "component", "typeGuid", "field", "placements"))
                 and card["fieldId"] == address["stableId"], "wrong_address", side)
        facts = analyze_source(files, address)
        _require(facts["readSet"] == hashes and facts["rootType"] == "Scene" and facts["chain"] == CHAIN
                 and {"read", "prefab", "update"} <= set(facts["permissions"])
                 and facts["references"]["placement"] == 1 and facts["references"]["inRoot"] == 2,
                 "shared_or_unwritable", side)
        _require(facts["layer"] == "default" and not facts["override"]["supplied"]
                 and facts["authoredText"] == "1" and facts["runtime"] == card["opacity"] == 1
                 and type(card["opacity"]) in (int, float), "unexpected_value", side)

        # Scene.Evaluate reports the declaration of a default. The UI projection
        # reports the component inheriting that default, in the shared Prefab.
        origin = dict(typeGuid=address["typeGuid"], stableId=address["stableId"], layer="default",
                      value=1, runtime=1, target=None, chain=CHAIN, placements=address["placements"])
        declaration = dict(origin, file="catalog:" + hashes["types.json"],
                           path=f"/types/{address['typeGuid']}/fields/{address['stableId']}/defaultText")
        _require(_canonical(card["layers"]) == _canonical([declaration]), "masked_value", side)
        index = binding["row"]
        _require(type(index) is int and 0 <= index < len(rows) and index not in by_row,
                 "ambiguous", "image row")
        row, ui_origin = rows[index], origins[index]
        button = _one((i for i, b in enumerate(panel["children"]) if b["localId"] == placement), side)
        child = _one((i for i, c in enumerate(panel["children"][button]["children"])
                      if c["localId"] == binding["localId"] and c["type"] == "Image"), "UI image")
        _require(binding["localId"] == placement + "1" and binding["button"] == placement
                 and row["rootGuid"] == int(UI, 16) and row["kind"] == "Image" and row["input"] == "Pass"
                 and str(row["localId"]) == str(ui_origin["localId"]) == binding["localId"]
                 and ui_origin["file"] == PANEL and ui_origin["path"] == f"/children/{button}/children/{child}"
                 and type(row["opacity"]) in (int, float) and row["opacity"] == 1
                 and _canonical(ui_origin["opacity"]) == _canonical(dict(origin, file=facts["file"],
                                                                         path=facts["path"])),
                 "wrong_projection", side)
        by_row[index] = (card, binding, facts)
    return by_row

def _texel(files):
    # A constant single-texel slice, distinct from the white brush for UI and glyphs.
    name = "art/blade.png"
    meta = json.loads(files[name + ".meta"])
    item = _one((s for s in meta["import"]["slices"] if s["localId"] == "7"), "blade slice")
    _require(item["rect"] == [0, 0, 1, 1], "wrong_slice", item["rect"])
    decoded = texture(Asset(meta["guid"], name, "Texture", files[name], (), {}))
    return int(meta["guid"], 16), decoded[8:12]


def _pick(files, view, point, pixel, bindings):
    x, y = point
    pick = view["pick"]
    _require((pick["x"], pick["y"]) == point, "wrong_point", "reported pick")
    guid, sample = _texel(files)
    layers = []
    remaining = 1.0
    for i in reversed(range(len(view["quads"]))):
        quad = view["quads"][i]
        if not (quad["x"] <= x < quad["x"] + quad["width"] and quad["y"] <= y < quad["y"] + quad["height"]):
            continue
        row = quad["row"]
        image = row in bindings
        _require((quad["guid"], quad["slice"]) == ((guid, 7) if image else (0, 0)),
                 "wrong_slice", f"quad {i}")
        color = quad["rgba"].to_bytes(4, "big")
        if image:
            color = [(c * s + 127) // 255 for c, s in zip(color, sample, strict=True)]
        alpha = color[3]
        weight = remaining * (alpha / 255)
        remaining *= 1 - alpha / 255
        layers.append((dict(quad=i, row=row, alpha=alpha, contribution=weight), color))
    _require(len(pick["contributors"]) == len(layers), "wrong_contribution", "missing draw")
    for (expected, _), actual in zip(layers, pick["contributors"], strict=True):
        _require(all(type(actual[k]) is int and actual[k] == expected[k] for k in ("quad", "row", "alpha"))
                 and type(actual["contribution"]) in (int, float)
                 and math.isclose(expected["contribution"], actual["contribution"], abs_tol=1e-9),
                 "wrong_contribution", expected["quad"])
    # Recompose only the chosen point. Whole-frame comparison is independent of EDIT.
    rgb = [0, 0, 0]
    for item, color in reversed(layers):
        a = item["alpha"]
        rgb = [(color[i] * a + dst * (255 - a) + 127) // 255 for i, dst in enumerate(rgb)]
    tolerance = 1 if layers and layers[0][0]["alpha"] != 255 else 0
    _require(pixel[3] == 255 and all(abs(pixel[i] - rgb[i]) <= tolerance for i in range(3)),
             "wrong_pixel", point)
    contributor = _one((c for c in pick["contributors"] if c["row"] in bindings), "sword draw")
    _require(contributor["contribution"] > 0 and pick["occluded"] is False, "occluded", point)
    card, binding, facts = bindings[contributor["row"]]
    _require(binding["button"] == "17" and pick["address"] == binding["address"]
             and contributor["alpha"] == 255, "wrong_address", "visible right sword")
    hit = _one((h for h in view["hits"] if (h["x"], h["y"]) == point), "input")
    index = hit["row"]
    _require(type(index) is int and 0 <= index < len(view["rows"]), "wrong_hit", index)
    button = view["rows"][index]
    _require(hit["localId"] == binding["button"] == str(button["localId"])
             and button["rootGuid"] == int(UI, 16) and button["kind"] == "Button"
             and hit["input"] == button["input"] == "Receive" and hit["action"] == button["action"] == 1
             and view["rows"][binding["row"]]["parent"] == index, "wrong_hit", "expected the input beneath the image")
    return card, binding["address"], hit, contributor, facts


def _locate(files, frame, rgba, point):
    pixel = _check_frame(frame, rgba, point)
    hashes = _hashes(files)
    _require(hashes == frame["hashes"] and _revision(hashes) == frame["revision"],
             "stale_source", "snapshot or declarations changed")
    # A plain redraw retains the active snapshot without reopening its files.
    reads = frame["reads"]
    expected_reads = set()
    if frame["sequence"] == 1:
        expected_reads = set(hashes)
    elif frame["action"] == "reload":
        expected_reads = {"nova.project.json", "assets.ids.json", "types.json", SCENE,
                          "assets/sword.json", "assets/card.json", "art/blade.png", "art/blade.png.meta"}
    _require(type(reads) is list and set(reads) == expected_reads,
             "stale_source", "unexpected read scope")
    bindings = _bindings(files, frame, hashes)
    card, address, hit, contributor, facts = _pick(files, frame["view"], point, pixel, bindings)
    ticket = {k: frame[k] for k in ("session", "pid", "sequence", "name", "revision", "sha256")}
    ticket.update(schema=1, framePin=_pin(frame), point=list(point), pixel=pixel, world=frame["game"]["world"],
                  scene=frame["game"]["scene"], instance=card["instance"], componentInstance=card["componentInstance"],
                  address=address, hit=hit, contributor=contributor, source=facts, readSet=hashes)
    ticket["ticketId"] = _pin(ticket)
    return deepcopy(ticket)


def _checked(action, *args):
    try:
        return action(*args)
    except EditError:
        raise
    except (PatchError, ImpactError) as exc:
        raise EditError(exc.code, exc.path) from exc
    except (ArithmeticError, AttributeError, CookError, LookupError, OSError, TypeError, ValueError) as exc:
        raise EditError("invalid_evidence", exc) from exc


def locate(project, frame, rgba, *, point=POINT):
    """Locate one visible Scene field, retaining the distinct UI button hit."""
    return _checked(lambda: _locate(_files(project), frame, rgba, tuple(point)))


def _candidate(project, frame, rgba, ticket, destination, create):
    source = Path(project).resolve(strict=True)
    files = _files(project)
    _require(ticket["framePin"] == _pin(frame) and ticket["readSet"] == _hashes(files)
             and ticket["sha256"] == sha256(rgba).hexdigest(), "stale_ticket", "different frame or source")
    actual = _locate(files, frame, rgba, POINT)
    _require(_canonical(ticket) == _canonical(actual), "stale_ticket", "wrong address or scope")
    address = actual["address"]
    expected, edit = plan_patch(files, address, expected=OLD, raw_value=b"0.5")
    _require(edit["file"] == SCENE and edit["start"] == edit["end"] and edit["outer"] == "17"
             and edit["relativePlacements"] == ["4"], "unauthorized_write", edit["file"])

    out = Path(destination).absolute()
    resolved = out.resolve()
    _require(out.name and ".." not in out.parts and not resolved.is_relative_to(ROOT)
             and not resolved.is_relative_to(source) and not source.is_relative_to(resolved),
             "unsafe_path", out)
    for parent in out.parents:
        _require(_plain(parent), "unsafe_path", parent)
    if create:
        try:
            out.mkdir()
        except FileExistsError as exc:
            raise EditError("destination_exists", out.name) from exc
        for name, data in expected.items():
            path = out / name
            path.parent.mkdir(parents=True, exist_ok=True)
            with path.open("xb") as stream:
                stream.write(data)

    candidate = _files(out)
    receipt = verify_patch(files, candidate, address, expected=OLD, raw_value=b"0.5")
    updated = analyze_source(candidate, address)
    left = analyze_source(candidate, dict(address, placements=["16", "4"]))
    _require(receipt == edit and updated["override"]["supplied"] and updated["runtime"] == .5
             and not left["override"]["supplied"] and left["runtime"] == 1,
             "wrong_result", "unexpected effective values")
    _require(_files(project) == files, "stale_ticket", "original changed during preview")
    return dict(ticketId=actual["ticketId"], edit=edit, readSet=actual["readSet"],
                writeSet={SCENE: updated["readSet"][SCENE]}, before=frame["revision"],
                after=_revision(updated["readSet"]), writesAuthorized=False)


def propose(project, frame, rgba, ticket, destination):
    """Create an independent candidate once. No existing output is overwritten."""
    return _checked(_candidate, project, frame, rgba, ticket, destination, True)


def verify(project, frame, rgba, ticket, candidate):
    """Recompute a candidate from a fresh sample and compare every byte on disk."""
    return _checked(_candidate, project, frame, rgba, ticket, candidate, False)
