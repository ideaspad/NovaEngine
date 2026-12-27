"""Compare two content publications independently of cache hits or misses."""
import re


def _digest(value):
    return isinstance(value, str) and re.fullmatch(r"[0-9a-f]{64}", value) is not None


def _comparable(previous, receipt):
    # The Builder verifies the selected directory. Check the comparison inputs
    # together here: a partial baseline would manufacture removals or reuse.
    if not isinstance(previous, dict) or previous.get("schema") != receipt.get("schema"):
        return False
    if not all(_digest(previous.get(k)) for k in ("buildId", "contentRevision", "compatibility")):
        return False
    imports = previous.get("imports")
    if not isinstance(imports, dict) or not isinstance(imports.get("keys"), dict):
        return False
    for guid, key in imports["keys"].items():
        if (not isinstance(guid, str) or not re.fullmatch(r"[0-9a-f]{16}", guid)
                or guid == "0" * 16 or not _digest(key)):
            return False
    profile = previous.get("profile")
    if profile == "shipping":
        return "sourceMap" not in previous
    mapping = previous.get("sourceMap")
    return (profile == "development" and isinstance(mapping, dict)
            and mapping.keys() == {"file", "sha256"}
            and mapping["file"] == "sources.json" and _digest(mapping["sha256"]))


def changes(previous: dict | None, receipt: dict) -> dict:
    """Report GUID membership and import-key changes against the last usable receipt.

    A first build, legacy receipt without import keys, or malformed baseline
    starts a fresh comparison. Old change reports and cache statistics are not
    inputs: a cold import can still have the same key as the previous version.
    """
    if not _comparable(previous, receipt):
        previous = {}
    old = previous.get("imports", {}).get("keys", {})
    new = receipt["imports"]["keys"]
    invalidated, unchanged = [], []
    for guid in sorted(old.keys() & new.keys()):
        if old[guid] == new[guid]:
            unchanged.append(guid)
        else:
            invalidated.append(guid)
    return {
        "added": sorted(new.keys() - old.keys()),
        "removed": sorted(old.keys() - new.keys()),
        "invalidated": invalidated,
        "unchanged": unchanged,
        "codeChanged": previous.get("buildId") != receipt["buildId"],
        "contentChanged": previous.get("contentRevision") != receipt["contentRevision"],
        "compatibilityChanged": previous.get("compatibility") != receipt["compatibility"],
        "mappingChanged": previous.get("sourceMap") != receipt.get("sourceMap"),
    }
