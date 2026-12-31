"""Generate local JSON Schema, complete names and check a REF component fields object."""
import argparse
from decimal import Decimal
import json
from pathlib import Path
import sys

if __package__:
    from .type_catalog import Catalog, CatalogError, INTEGER_BOUNDS
else:
    from type_catalog import Catalog, CatalogError, INTEGER_BOUNDS


def encode(value):
    """Write finite decimals as JSON numbers without a binary64 conversion."""
    if isinstance(value, Decimal):
        if not value.is_finite():
            raise ValueError("non-finite number")
        return str(value)
    if isinstance(value, dict):
        return "{" + ",".join(json.dumps(key) + ":" + encode(child) for key, child in value.items()) + "}"
    if isinstance(value, list):
        return "[" + ",".join(encode(v) for v in value) + "]"
    return json.dumps(value, allow_nan=False)


def _property(field):
    kind = field["type"]
    schema = {"title": field["name"], "x-nova-field-id": field["stableId"], "x-nova-unit": field["unit"],
              "x-nova-type": kind, "x-nova-permissions": field["permissions"]}
    if kind == "Texture":
        # Existence, local identity bounds and target type need the resource reader.
        schema.update(type="object", additionalProperties=False, properties={
            "guid": {"type": "string", "pattern": "^[0-9a-f]{16}$", "not": {"const": "0" * 16}},
            "key": {"type": "string", "pattern": r"\S"},
            "localId": {"type": "string", "pattern": "^[1-9][0-9]{0,19}$"}
        }, oneOf=[{"required": ["guid"]}, {"required": ["key"]}])
    elif kind == "float32":
        schema["type"] = "number"
    else:
        low, high = INTEGER_BOUNDS[kind]
        schema.update(type="integer", minimum=low, maximum=high)
    for name in ("minimum", "maximum", "default"):
        text = field[name + "Text"]
        if text is not None:
            schema[name] = Decimal(text)
    return schema


def fields_schema(catalog, type_name, *, partial=False):
    """Produce the fields-object schema. Overlays do not supply defaults."""
    item = catalog.describe(type_name)
    properties, required, constraints = {}, [], []
    for field in catalog.complete(type_name):
        prop = _property(field)
        if partial:
            prop.pop("default", None)
        properties[field["name"]] = prop
        names = [field["name"], *field["aliases"]]
        for alias in field["aliases"]:
            properties[alias] = dict(prop, deprecated=True)
            properties[alias].pop("default", None)
        mandatory = field["required"] and not partial
        if field["aliases"]:
            choices = [{"required": [name]} for name in names]
            if not mandatory:
                choices = [*choices, {"not": {"anyOf": choices}}]
            constraints.append({"oneOf": choices})
        elif mandatory:
            required.append(field["name"])
    result = {"$schema": "https://json-schema.org/draft/2020-12/schema", "title": type_name,
              "x-nova-guid": item["guid"], "x-nova-digest": catalog.digest, "x-nova-version": catalog.version,
              "type": "object", "properties": properties, "additionalProperties": False}
    if required:
        result["required"] = required
    if constraints:
        result["allOf"] = constraints
    return result


def query(catalog, type_name, verb, *, prefix="", raw=None, partial=False):
    if verb == "schema":
        return fields_schema(catalog, type_name, partial=partial)
    item = catalog.describe(type_name)
    response = dict(digest=catalog.digest, version=catalog.version, guid=item["guid"], type=type_name)
    if verb == "complete":
        response["fields"] = catalog.complete(type_name, prefix)
    elif verb == "check":
        fields = catalog.read_fields(type_name, raw, partial=partial)
        response["fields"] = {fid: dict(name=f.name, sourceName=f.source_name, value=f.value, supplied=f.supplied)
                              for fid, f in fields.items()}
    else:
        raise ValueError(f"unknown query: {verb}")
    return response


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--catalog", type=Path, required=True)
    parser.add_argument("--version", type=int, required=True)
    parser.add_argument("--digest", required=True)
    parser.add_argument("--type", required=True)
    parser.add_argument("--development", action="store_true")
    commands = parser.add_subparsers(dest="verb", required=True)
    commands.add_parser("schema").add_argument("--partial", action="store_true")
    commands.add_parser("complete").add_argument("--prefix", default="")
    check = commands.add_parser("check")
    check.add_argument("--fields", type=Path, required=True)
    check.add_argument("--partial", action="store_true")
    args = parser.parse_args()
    try:
        catalog = Catalog.from_bytes(args.catalog.read_bytes(), version=args.version, digest=args.digest,
                                     development=args.development)
        result = query(catalog, args.type, args.verb, prefix=getattr(args, "prefix", ""),
                       raw=args.fields.read_bytes() if args.verb == "check" else None,
                       partial=getattr(args, "partial", False))
        print(encode(result))
    except CatalogError as error:
        print(encode(dict(error=error.code, path=error.path, stableId=error.stable_id)), file=sys.stderr)
        return 2
    except OSError as error:
        print(str(error), file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
