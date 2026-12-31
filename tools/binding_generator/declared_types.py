"""Export REF component declarations to a standalone source-precision catalog.

Native inputs are LIB project declarations, *not* the rounded description.json.
Managed inputs come from the offline Roslyn reader. Neither input is a game
asset. One validated catalog drives both bindings and the data-only reader.
"""
import argparse
from decimal import Decimal, InvalidOperation
from pathlib import Path
import re
import sys
import tempfile

if __package__:
    from . import library_metadata as lib
    from .declaration_bindings import bindings
else:
    import library_metadata as lib
    from declaration_bindings import bindings


def _id(token, where):
    lib.check(isinstance(token, str) and re.fullmatch(r"[1-9][0-9]{0,19}", token),
              where, f"expected positive decimal field ID, got {token!r}")
    return lib.number(int(token), where)


def _identity(item, where):
    guid = lib.guid(item.get("guid"), where)
    lib.check(item["guid"] == guid, where, "expected lowercase type GUID")
    lib.name(item.get("name"), where)
    lib.name(item.get("provider"), where)
    return guid


def _numeric(token, kind, where):
    if token is None:
        return None
    lib.check(isinstance(token, str) and
              re.fullmatch(r"-?(?:0|[1-9][0-9]*)(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?", token),
              where, "expected a JSON number as text")
    value = Decimal(token)
    if kind == "float32":
        lib.float32(value, where)
    else:
        lib.check(re.fullmatch(r"-?[0-9]+", token), where, "expected integer text")
        low, high = (0, 2**32) if kind == "uint32" else (-2**31, 2**31)
        lib.check(low <= value < high, where, f"outside {kind}")
    return value


def _field(field, where):
    where += f".{field['name']}[{field['stableId']}]"
    unit = lib.text(field["unit"], where)
    lib.check(unit.isprintable(), where, "invalid unit")
    field["finite"] = field["type"] == "float32"
    field["referenceType"] = "Texture" if field["type"] == "Texture" else None
    if field["referenceType"] is None:
        low, high, value = (_numeric(field[key], field["type"], where + "." + key)
                            for key in ("minimumText", "maximumText", "defaultText"))
        lib.check(low is None or high is None or low <= high, where, "inverted range")
        if value is not None:
            lib.check((low is None or value >= low) and (high is None or value <= high),
                      where, "default outside range")
    return field


def _native(raw, where):
    # Validate the selected LIB declaration with its existing setter, capability,
    # method and permission checks, then take source numbers from the original.
    item = lib.validate_type(raw, where)
    _identity(raw, where)
    originals = {f["id"]: f for f in raw["fields"]}
    fields = []
    for f in item["fields"]:
        source = originals[f["id"]]
        low, high = map(str, source["range"]) if "range" in source else (None, None)
        fields.append(_field(dict(
            stableId=f["stableId"], name=f["name"], member=f["name"], type=f["type"],
            unit=f["unit"], required=f["required"], permissions=f["permissions"], aliases=f["aliases"],
            defaultText=str(source["default"]) if "default" in source else None,
            minimumText=low, maximumText=high, development=f.get("development", False)), where))
    return dict(guid=item["guid"], name=item["name"], provider=item["provider"], origin="native",
                fields=fields, retiredIds=item["retiredIds"])


def _managed(raw, where):
    lib.record(raw, where, "guid name provider managedType isValueType retiredIds fields")
    _identity(raw, where)
    symbol = raw.get("managedType")
    lib.check(isinstance(symbol, str) and all(re.fullmatch(r"@?[a-zA-Z_][a-zA-Z_0-9]*", part)
              for part in symbol.split(".")) and type(raw.get("isValueType")) is bool,
              where, "invalid managed type")
    retired = lib.unique(raw.get("retiredIds"), where, _id)
    fields, members = [], set()
    keys = "stableId name member type unit permissions aliases defaultText minimumText maximumText"
    for f in lib.array(raw.get("fields"), where):
        lib.record(f, where, keys)
        lib.check(set(f) == set(keys.split()), where, "incomplete managed field")
        at = f"{where}.{f['member']}"
        key = _id(f["stableId"], at)
        lib.check(f["type"] in ("int32", "uint32", "float32"), at, "invalid managed field type")
        member = f["member"]
        lib.check(isinstance(member, str) and re.fullmatch(r"[a-zA-Z_][a-zA-Z0-9_]*", member)
                  and member not in members, at, "invalid or duplicate managed member")
        members.add(member)
        permissions = lib.unique(f["permissions"], at)
        lib.check({"create", "read"} <= set(permissions) <= lib.PERMISSIONS, at, "invalid permissions")
        lib.check("write" not in permissions or {"update", "inspect"} <= set(permissions),
                  at, "development write requires inspect and update")
        fields.append(_field(dict(f, id=key, permissions=permissions, aliases=lib.unique(f["aliases"], at),
                                  development=False, required=f["defaultText"] is None), where))
    lib.check(fields, where, "missing declared fields")
    by_id, _ = lib.field_index(fields, retired, where)
    for f in fields:
        del f["id"]
    return dict(raw, origin="managed", retiredIds=list(map(str, retired)),
                fields=[by_id[n] for n in sorted(by_id)])


def _history(paths):
    previous = {}
    for path in paths:
        document = lib.read(path)
        lib.check(isinstance(document, dict), path, "expected declaration history")
        ref = "schemaVersion" in document
        if ref:
            lib.check(type(document["schemaVersion"]) is int and document["schemaVersion"] == 1,
                      path, "unsupported history schema")
        for item in lib.array(document.get("types"), path):
            lib.check(isinstance(item, dict), path, "invalid historical type")
            guid = lib.guid(item.get("guid"), path)
            lib.check(guid not in previous, path, f"duplicate history for {guid}")
            key, other = ("retiredIds", "retired") if ref else ("retired", "retiredIds")
            lib.check(key in item and other not in item, path, "ambiguous retirement history")
            retired = lib.unique(item[key], path, _id if ref else lib.number)
            fields = []
            for field in lib.array(item.get("fields"), path):
                lib.check(isinstance(field, dict) and ("stableId" in field) == ref and ("id" in field) != ref,
                          path, "ambiguous historical field ID")
                fid = _id(field["stableId"], path) if ref else lib.number(field["id"], path)
                fields.append(dict(id=fid, name=field.get("name"), aliases=field.get("aliases", [])))
            lib.field_index(fields, retired, str(path))
            previous[guid] = dict(name=lib.name(item.get("name"), path), retired=retired, fields=fields)
    return previous


def _check_history(item, previous, where):
    guid = item["guid"]
    if guid not in previous:
        return
    # Reuse the LIB identity ledger even for CLR members. It checks deletions,
    # tombstone loss and name/alias reassignment before development filtering.
    fields = [dict(field, id=int(field["stableId"])) for field in item["fields"]]
    current = dict(item, fields=fields, retired=list(map(int, item["retiredIds"])))
    lib.reference_impact(current, previous, [], where)
    accepted = {f["id"]: {f["name"], *f["aliases"]} for f in fields}
    for old in previous[guid]["fields"]:
        if old["id"] in accepted:
            lib.check({old["name"], *old["aliases"]} <= accepted[old["id"]], where,
                      f"missing historical name mapping for field {old['id']}")


def build_catalog(*, native=(), managed=(), history=(), version=1, development=False):
    """Consume original declarations and optional LIB/REF retirement histories."""
    lib.number(version, "version", 2**32)
    previous = _history(history)
    by_id, names, symbols = {}, set(), set()
    prior_names = {old["name"]: guid for guid, old in previous.items()}
    lib.check(len(prior_names) == len(previous), "history", "duplicate historical type name")
    for paths, convert, version_key in ((native, _native, "schema"), (managed, _managed, "schemaVersion")):
        for path in paths:
            data = lib.read(path)
            lib.check(isinstance(data, dict) and type(data.get(version_key)) is int and data[version_key] == 1,
                      path, "unsupported declaration schema")
            for raw in lib.array(data.get("types"), path):
                lib.check(isinstance(raw, dict), path, "expected type")
                where = f"{path}/{raw.get('name')}"
                item = convert(raw, where)
                guid, name = item["guid"], item["name"]
                lib.check(guid not in by_id, where, f"duplicate type GUID {guid}")
                lib.check(name not in names, where, f"duplicate serialized type name {name}")
                lib.check(prior_names.get(name, guid) == guid, where, f"historical type {name} reassigned")
                names.add(name)
                if item["origin"] == "managed":
                    symbol = item["managedType"].replace("@", "")
                    lib.check(symbol not in symbols, where, f"duplicate managed type {symbol}")
                    symbols.add(symbol)
                _check_history(item, previous, where)
                if not development:
                    item["fields"] = [visible for field in item["fields"]
                                      if (visible := lib.public_field(field)) is not None]
                by_id[guid] = item
    lib.check(by_id, "types", "no declared types")
    return dict(schemaVersion=1, version=version, development=development,
                types=[by_id[key] for key in sorted(by_id)])


def export(directory, **inputs):
    """Publish a fresh directory only after both consumers have been generated."""
    catalog = build_catalog(**inputs)
    source = lib.canonical(catalog)
    digest = lib.checksum(source)
    files = {"types.json": source, **bindings(catalog, digest)}
    if directory.exists():
        raise ValueError(f"{directory}: output exists, select a fresh directory")
    directory.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=directory.parent) as stage:
        output = Path(stage) / "catalog"
        output.mkdir()
        for name, text in files.items():
            (output / name).write_bytes(text.encode("utf-8"))
        output.rename(directory)
    return digest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native", action="append", type=Path, default=[], help="LIB source declarations")
    parser.add_argument("--managed", action="append", type=Path, default=[], help="Roslyn export JSON")
    parser.add_argument("--history", action="append", type=Path, default=[], help="LIB history or prior REF catalog")
    parser.add_argument("--version", type=int, default=1)
    parser.add_argument("--development", action="store_true")
    parser.add_argument("--out", required=True, type=Path)
    args = vars(parser.parse_args())
    try:
        print(export(args.pop("out"), **args))
    except (ValueError, OSError, InvalidOperation) as error:
        print(error, file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
