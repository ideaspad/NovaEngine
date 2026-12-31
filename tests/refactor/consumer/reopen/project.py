"""Byte-exact save plans for the public StarlightShop A project. No file I/O."""

from hashlib import sha256
import json


STEPS = (
    "initial", "held", "scene", "released", "sceneBad", "sceneFixed",
    "prefab", "prefabBad", "prefabFixed", "label", "uiBad", "uiFixed", "width",
    "beforeDown", "beforeBirth", "beforeSample", "beforeEnd", "vfxBad",
    "oldDown", "oldBirth", "oldEnd", "vfx", "afterDown", "afterBirth",
    "afterSample", "afterEnd", "scoped", "restored",
)

_SCENE, _SWORD, _PANEL, _STARS = ("assets/" + name + ".json" for name in ("scene", "sword", "panel", "stars"))
SAVES = {
    "scene": _SCENE, "sceneBad": _SCENE, "sceneFixed": _SCENE,
    "prefab": _SWORD, "prefabBad": _SWORD, "prefabFixed": _SWORD,
    "label": _PANEL, "uiBad": _PANEL, "uiFixed": _PANEL, "width": _PANEL,
    "vfxBad": _STARS, "vfx": _STARS, "scoped": _SCENE, "restored": _SCENE,
}

# Same complete, unedited 11-file inventory as portable/portable.py PROJECT.
_ORIGINAL = "7a15b4cdafca7ec93acbc841efd20bcb108121c01b43428704651e8f43143e08"


def _local(items, identity):
    match, = (item for item in items if item["localId"] == identity)
    return match


def variants(original):
    """Return ordered save-name -> {relative path: bytes}, never a whole-project rewrite."""
    if type(original) is not dict or any(type(k) is not str or type(v) is not bytes for k, v in original.items()):
        raise ValueError("expected relative file names and exact bytes")
    hashes = {k: sha256(v).hexdigest() for k, v in original.items()}
    encoded = (json.dumps(hashes, sort_keys=True, separators=(",", ":")) + "\n").encode()
    if sha256(encoded).hexdigest() != _ORIGINAL:
        raise ValueError("expected the original StarlightShop A inventory")

    docs = {path: json.loads(original[path]) for path in dict.fromkeys(SAVES.values())}
    changes = {}

    def save(phase, owner, field, value):
        owner[field] = value
        path = SAVES[phase]
        raw = json.dumps(docs[path], ensure_ascii=False, allow_nan=False, indent=2) + "\n"
        changes[phase] = {path: raw.encode("utf-8")}

    placement = _local(docs[_SCENE]["children"], "17")
    override = dict(placements=["4"], node="9", component="11", field="opacity", value=0.5)
    save("scene", placement, "overrides", [override])
    save("sceneBad", override, "node", "99")
    save("sceneFixed", override, "node", "9")

    blade = _local(docs[_SWORD]["children"], "9")
    fields = _local(blade["components"], "11")["fields"]
    save("prefab", fields, "opacity", 0.75)
    save("prefabBad", fields, "opacity", True)
    save("prefabFixed", fields, "opacity", 0.75)

    button = _local(docs[_PANEL]["children"], "17")
    label = _local(button["children"], "174")
    save("label", label, "text", "星尘")
    save("uiBad", label, "text", "")
    save("uiFixed", label, "text", "星尘")
    save("width", button["layout"], "width", 120)

    emitter = _local(docs[_STARS]["emitters"], "9007199254740992")
    save("vfxBad", emitter, "count", -1)
    save("vfx", emitter, "count", 6)
    save("scoped", override, "value", 0.3)
    changes["restored"] = {path: original[path] for path in docs}
    return changes
