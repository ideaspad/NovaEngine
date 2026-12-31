"""Generate a project's native type adapters, canonical descriptions and change report.

The source is a selected set of project declarations. Each type gets a flat
Definition, a typed API whose implementation belongs to its provider, and a
target-specific entry in the existing project registration plan. No native
object layouts, field addresses or generated products are persisted as inputs.

One invocation owns the entire selected project registry for a linked image.
Merge declarations before generation. Linking static archives with independent
SelectedTypes definitions would silently select one registry by link order.
"""
import argparse
from decimal import Decimal, InvalidOperation
from hashlib import sha256
import importlib.util
import json
from pathlib import Path
import re
import shutil
import stat
import struct
import sys
import tempfile


def registration_module(path=None):
    if path is None:
        path = Path(__file__).resolve().parents[2] / "engine/bridges/registration/generate.py"
    check(path.is_file() and path.suffix == ".py", path, "missing registration generator")
    spec = importlib.util.spec_from_file_location("nova_registration", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


GENERATOR_VERSION = 1
PRIMITIVES = {"Texture": "Texture", "float32": "float", "uint32": "uint32_t"}
PARAMETERS = {"Context*&", "Context&", "Token", "Token&", "const Definition&", "Definition&",
              "float", "uint32_t", "Texture"}
PERMISSIONS = {"create", "read", "update", "prefab", "inspect", "write"}
KEYWORDS = set("""alignas alignof and and_eq asm auto bitand bitor bool break case catch char char8_t char16_t
char32_t class compl concept const consteval constexpr constinit const_cast continue co_await co_return
co_yield decltype default delete do double dynamic_cast else enum explicit export extern false float for
friend goto if inline int long mutable namespace new noexcept not not_eq nullptr operator or or_eq private
protected public register reinterpret_cast requires return short signed sizeof static static_assert static_cast
struct switch template this thread_local throw true try typedef typeid typename union unsigned using virtual
void volatile wchar_t while xor xor_eq""".split())
STATUS = ["Ok", "Invalid", "Stale", "Conflict", "Capacity", "Denied", "Incompatible", "Failed",
          "Pending", "Unsupported", "Unavailable", "Cancelled"]
MISMATCH = ["None", "Version", "Signature", "Digest"]
NATIVE_NAMES = {"Api", "Context", "Contract", "Definition", "Importer", "Input", "Inspection", "Kind",
                "Mismatch", "Result", "Status", "Texture", "Token", "uint8_t", "uint32_t", "uint64_t", "size_t"}
HEADER_MACRO = re.compile(r"NULL|offsetof|errno|SIZE_MAX|(?:SIG_ATOMIC|PTRDIFF|WCHAR|WINT)_(?:MAX|MIN)|"
                          r"U?INT(?:_FAST|_LEAST)?(?:8|16|32|64|PTR|MAX)_(?:C|MIN|MAX|WIDTH)")


def check(condition, location, message):
    if not condition:
        raise ValueError(f"{location}: {message}")


def canonical(value):
    return json.dumps(value, sort_keys=True, ensure_ascii=False, allow_nan=False,
                      separators=(",", ":")) + "\n"


def checksum(text):
    return sha256(text.encode("utf-8")).hexdigest()


def reject_constant(value):
    raise ValueError(f"invalid JSON constant {value}")


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        check(key not in result, key, "duplicate JSON key")
        result[key] = value
    return result


def read(path):
    try:
        return json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique_object,
                          parse_float=Decimal, parse_constant=reject_constant)
    except (InvalidOperation, ValueError) as exc:
        raise ValueError(f"{path}: {exc}") from exc


def record(data, location, allowed):
    check(isinstance(data, dict), location, "expected object")
    extra = sorted(set(data) - set(allowed.split()))
    check(not extra, location, f"unknown keys {extra}")
    return data


def array(data, location):
    check(isinstance(data, list), location, "expected array")
    return data


def text(value, location):
    check(isinstance(value, str) and value.strip(), location, "expected nonempty text")
    return value


def name(value, location):
    check(isinstance(value, str) and re.fullmatch("[A-Za-z][A-Za-z0-9_]*", value)
          and "__" not in value and value not in KEYWORDS, location, f"invalid name {value!r}")
    return value


def member_name(value, location, method=False):
    name(value, location)
    check(not HEADER_MACRO.fullmatch(value) and value not in NATIVE_NAMES
          and not (method and pascal(value) in NATIVE_NAMES), location, f"reserved native member {value}")


def number(value, location, limit=2**64):
    check(type(value) is int and 0 < value < limit, location, f"invalid positive id/version {value!r}")
    return value


def guid(value, location):
    check(isinstance(value, str) and re.fullmatch("[0-9a-fA-F]{16}", value) and int(value, 16),
          location, f"invalid TypeGUID {value!r}")
    return value.lower()


def unique(values, location, validate=name):
    result = [validate(x, location) for x in array(values, location)]
    check(len(result) == len(set(result)), location, f"duplicate values {result}")
    return sorted(result)


def float32(value, location):
    # Binary32 values and their adjacent midpoints are exact in binary64.
    # Compare the original decimal at each step, never a pre-rounded double.
    check(type(value) in (int, float, Decimal), location, "expected numeric float32")
    exact = Decimal(value)
    check(exact.is_finite(), location, "nonfinite float32")
    if not exact:
        return 0.0
    magnitude = exact.copy_abs()
    check(magnitude < Decimal(2**128 - 2**103), location, "float32 overflow")

    def binary(bits):
        return struct.unpack("<f", struct.pack("<I", bits))[0]

    low, high = 0, 0x7f7fffff
    while low < high:
        mid = (low + high + 1) // 2
        if Decimal.from_float(binary(mid)) <= magnitude:
            low = mid
        else:
            high = mid - 1
    if low != 0x7f7fffff:
        midpoint = Decimal.from_float((binary(low) + binary(low + 1)) / 2)
        if magnitude > midpoint or (magnitude == midpoint and low & 1):
            low += 1
    check(low != 0, location, "float32 underflow")
    return -binary(low) if exact.is_signed() else binary(low)


def label(item, loc):
    check(isinstance(item, dict), loc, "expected object")
    return f"{loc}/{item.get('name', '?')}#{item.get('id', '?')}"


def validate_method(item, loc):
    loc = label(item, loc)
    record(item, loc, "id name phase effect failure parameters")
    number(item.get("id"), loc)
    member_name(item.get("name"), loc, method=True)
    check(item.get("phase") in ("setup", "active", "shutdown"), loc, "invalid phase")
    for key in ("effect", "failure"):
        text(item.get(key), loc)
    for p in array(item.get("parameters"), loc):
        check(isinstance(p, str) and p in PARAMETERS, loc, f"unknown parameter type {p!r}")
    return {**item, "stableId": str(item["id"]), "result": "Result", "noexcept": True, "permissions": ["call"]}


def validate_field(item, loc, capabilities):
    loc = label(item, loc)
    record(item, loc, "id name aliases type unit required direction default range finite permissions setter development")
    number(item.get("id"), loc)
    member_name(item.get("name"), loc)
    text(item.get("unit"), loc)
    kind = item.get("type")
    check(isinstance(kind, str) and kind in PRIMITIVES, loc, f"missing type {kind!r}")
    required = item.get("required")
    dev = item.get("development", False)
    check(type(required) is bool and type(dev) is bool, loc, "required and development must be booleans")
    result = dict(item)
    result["stableId"] = str(item["id"])
    result["aliases"] = unique(item.get("aliases", []), loc + ".aliases")
    result["permissions"] = unique(item.get("permissions"), loc + ".permissions")
    perms = set(result["permissions"])
    check(perms <= PERMISSIONS, loc, f"unknown permissions {sorted(perms - PERMISSIONS)}")
    if dev:
        check(perms == {"inspect"} and item.get("direction") == "out" and not required,
              loc, "development counters are inspect-only")
        check(kind == "uint32" and not {"default", "setter", "finite", "range"} & item.keys(),
              loc, "invalid development counter")
        return result
    check(item.get("direction") == "inout" and {"create", "read"} <= perms, loc, "invalid Definition access")
    check(("setter" in item) == ("update" in perms), loc, "update needs a declared setter")
    if "write" in perms:
        check({"update", "inspect"} <= perms and kind == "float32", loc, "unsupported development write")
    if "setter" in item:
        name(item["setter"], loc)
    check(required == ("default" not in item), loc, "required/default conflict")
    if kind == "Texture":
        check("Texture" in capabilities, loc, "missing Texture capability")
        check(required and not {"range", "finite", "setter"} & item.keys(), loc, "invalid texture constraints")
    elif kind == "float32":
        limits = array(item.get("range"), loc + ".range")
        check(item.get("finite") is True and len(limits) == 2, loc, "finite closed range required")
        low, high = [float32(x, loc + ".range") for x in limits]
        check(low <= high and limits[0] <= limits[1], loc, "inverted range")
        result["range"] = [low, high]
        if not required:
            value = float32(item["default"], loc + ".default")
            check(low <= value <= high and limits[0] <= item["default"] <= limits[1],
                  loc, "default outside range")
            result["default"] = value
    else:
        check(not {"range", "finite"} & item.keys(), loc, "unsupported uint32 constraints")
        if not required:
            value = item["default"]
            check(type(value) is int and 0 <= value < 2**32, loc, "invalid uint32 default")
    return result


def field_index(fields, retired, loc):
    ids = {}
    names = {}
    for f in fields:
        where = label(f, loc)
        key = number(f.get("id"), where)
        check(key not in retired, where, f"reused retired field {key}")
        check(key not in ids, where, f"duplicate field id {key}, first {ids.get(key)}")
        ids[key] = f
        for alias in [name(f.get("name"), where), *unique(f.get("aliases", []), where)]:
            check(alias not in names, where, f"duplicate field name or alias {alias}, first field {names.get(alias)}")
            names[alias] = key
    return ids, names


def validate_type(item, loc):
    record(item, loc, "guid name provider ownership thread capabilities fields methods retired example")
    key = guid(item.get("guid"), loc)
    type_name = name(item.get("name"), loc)
    loc = f"{loc}/{type_name} {key}"
    name(type_name.lower(), loc)
    name(item.get("provider"), loc)
    text(item.get("ownership"), loc)
    text(item.get("thread"), loc)
    if "example" in item:
        check(re.fullmatch(r"[A-Za-z][A-Za-z0-9_]*\.cpp", text(item["example"], loc)), loc, "invalid example path")
    caps = unique(item.get("capabilities"), loc + ".capabilities")
    check(set(caps) <= {"Texture"}, loc, f"unavailable capabilities {caps}")
    retired = unique(item.get("retired"), loc + ".retired", number)
    fields = [validate_field(f, loc, caps) for f in array(item.get("fields"), loc)]
    field_index(fields, retired, loc)
    check(len({pascal(f["name"]) for f in fields}) == len(fields), loc, "duplicate accessor name")
    snapshot_names = {"dirty", "value"} | {"pending" + pascal(f["name"]) for f in fields if "setter" in f}
    for field in fields:
        if field.get("development"):
            check(field["name"] not in snapshot_names, label(field, loc), "inspection member collision")
    check(any(not f.get("development") for f in fields), loc, "no public fields")
    methods = [validate_method(m, loc) for m in array(item.get("methods"), loc)]
    check(methods and len({m["id"] for m in methods}) == len(methods), loc, "missing or duplicate method id")
    by_name = {m["name"]: m for m in methods}
    check(len({pascal(m["name"]) for m in methods}) == len(methods), loc, "duplicate implementation name")
    for f in fields:
        if "setter" in f:
            setter = by_name.get(f["setter"])
            expected = ["Context&", "Token", PRIMITIVES[f["type"]]]
            check(setter and setter["parameters"] == expected and setter["phase"] == "active",
                  label(f, loc), f"missing or incompatible setter {f['setter']}")
    return {**item, "guid": key, "capabilities": caps, "retired": retired, "retiredIds": [str(x) for x in retired],
            "fields": sorted(fields, key=lambda f: f["id"]), "methods": sorted(methods, key=lambda m: m["id"])}


def public_field(field):
    if field is None or field.get("development"):
        return None
    # Partial history may omit permissions. Keep that distinction when
    # comparing public fields, so absent history cannot invent a change.
    if "permissions" in field:
        return {**field, "permissions": sorted(set(field["permissions"]) - {"inspect", "write"})}
    return field


def reference_impact(item, history, references, source, development=True):
    key = item["guid"]
    loc = f"{source}/{item['name']} {key}"
    fields, names = field_index(item["fields"], item["retired"], loc)
    previous = history.get(key)
    previous = previous if previous is not None else {"fields": [], "retired": []}
    old_retired = unique(previous.get("retired"), loc + ".history.retired", number)
    old, before_names = field_index(array(previous.get("fields"), loc), old_retired, loc + ".history")
    for fid, prior in old.items():
        where = label(prior, loc + ".history")
        previous_field = dict(prior)
        for key_name in ("permissions", "aliases"):
            if key_name in prior:
                previous_field[key_name] = unique(prior[key_name], where + "." + key_name)
        if prior.get("type") == "float32":
            if "default" in prior:
                previous_field["default"] = float32(prior["default"], where + ".default")
            if "range" in prior:
                limits = array(prior["range"], where)
                check(len(limits) == 2, where, "invalid previous range")
                previous_field["range"] = [float32(v, where + ".range") for v in limits]
        old[fid] = previous_field
    for fid in old_retired:
        check(fid not in fields, loc, f"reused historical retired field {fid}")
        check(fid in item["retired"], loc, f"dropped retired field {fid}")
    for alias, fid in before_names.items():
        check(names.get(alias, fid) == fid, loc, f"alias {alias} reassigned from field {fid} to {names.get(alias)}")
    refs = []
    for ref in references:
        if ref["guid"] != key:
            continue
        path = ref["source"] + "/" + ref["field"]
        used = set()
        for member in ref["members"]:
            fid = names.get(member)
            check(fid is not None, f"{path}/{member}", f"{loc}: unresolved field {before_names.get(member, '?')}")
            check(fid not in used, path, f"duplicate reference to {loc} field {fid}")
            check("prefab" in fields[fid]["permissions"], path, f"{loc} field {fid} is not configurable")
            used.add(fid)
        for f in fields.values():
            check(not f["required"] or f["id"] in used, path, f"{loc} missing required field {f['id']}")
        refs.append((path, used))
    changes = []
    for fid in sorted(set(old) | set(fields)):
        prior = old.get(fid)
        current = fields.get(fid)
        if current is None:
            check(fid in item["retired"], loc, f"deleted field {fid} must be retired")
        # Validate retirement, aliases and references against the complete
        # schema first. Older history may omit the development flag entirely.
        if not development:
            if current and current.get("development") and prior and "development" not in prior:
                continue
            prior, current = public_field(prior), public_field(current)
            if prior is None and current is None:
                continue
        if current is None:
            keys = ["removed"]
        elif prior is None:
            keys = ["added"]
        else:
            keys = [k for k in ("name", "type", "unit", "required", "default", "range", "finite",
                                "permissions", "aliases", "direction", "setter", "development")
                    if (k in prior or k in ("default", "range", "finite")) and prior.get(k) != current.get(k)]
        if keys:
            changes.append({"guid": key, "id": fid, "stableId": str(fid), "changes": keys,
                            "references": sorted(path for path, used in refs if fid in used),
                            "omitted": sorted(path for path, used in refs if fid not in used),
                            "before": {k: prior.get(k) for k in keys} if prior else None,
                            "after": {k: current.get(k) for k in keys} if current else None})
    return changes


def pascal(value):
    return value[:1].upper() + value[1:]



def flat_records(item):
    return {
        "Token": [("owner", "uint64_t"), ("slot", "uint32_t"), ("generation", "uint32_t")],
        "Texture": [("guid", "uint64_t"), ("localId", "uint64_t"), ("hasLocalId", "uint32_t")],
        "Definition": [(f["name"], PRIMITIVES[f["type"]]) for f in item["fields"]],
        "Result": [("status", "Status"), ("field", "uint64_t"), ("mismatch", "Mismatch")],
        "Contract": [("version", "uint32_t"), ("signature", "uint64_t"), ("digest", "uint8_t[32]")],
    }


def native_layout(item):
    sizes = {"uint64_t": (8, 8), "uint32_t": (4, 4), "float": (4, 4), "Status": (4, 4),
             "Mismatch": (4, 4), "uint8_t[32]": (32, 1)}
    layout = {}
    for kind, members in flat_records(item).items():
        offsets = []
        size, align = 0, 1
        for member, field_type in members:
            width, boundary = sizes[field_type]
            size = (size + boundary - 1) // boundary * boundary
            offsets.append({"name": member, "type": field_type, "offset": size})
            size += width
            align = max(align, boundary)
        size = (size + align - 1) // align * align
        sizes[kind] = size, align
        layout[kind] = {"size": size, "alignment": align, "members": offsets}
    return layout


def describe(project, types, plans, platform):
    public = []
    for item in types:
        fields = [visible for field in item["fields"] if (visible := public_field(field)) is not None]
        public.append({**item, "fields": fields})
    for item in public:
        item["records"] = native_layout(item)
        item["namespace"] = "nova::" + item["name"].lower()
    abi = {
        "types": [{"guid": t["guid"], "records": t["records"],
                   "methods": [{k: m[k] for k in ("id", "name", "parameters", "result", "noexcept")}
                               for m in t["methods"]]} for t in public],
        "statusCodes": {key: i for i, key in enumerate(STATUS)},
        "mismatchCodes": {key: i for i, key in enumerate(MISMATCH)},
    }
    return {"schema": project["schema"], "version": project["version"], "generator": GENERATOR_VERSION,
            "signature": checksum(canonical(abi))[:16], "types": public,
            "statusCodes": abi["statusCodes"], "mismatchCodes": abi["mismatchCodes"],
            "platform": platform, "targets": {k: v["modules"] for k, v in plans.items()},
            "resource": {"guid": "nonzero uint64", "localId": "optional uint64, presence via hasLocalId",
                         "sourceLocalId": "canonical unsigned decimal string, reject overflow"},
            "compatibility": "Bind compares version, signature and digest in order before returning Api",
            "identity": "Use stableId and retiredIds as decimal strings in clients without exact uint64 JSON numbers",
            "scope": "Contexts and tokens belong to one linked SDK image. Separate modules share the host binding."}


def literal(value):
    # The input has already been rounded once to a representable float32.
    return repr(float(value)) + "f"


def field_decl(field):
    initial = "{}"
    if "default" in field:
        value = field["default"]
        initial = " = " + (literal(value) if field["type"] == "float32" else f"{value}u")
    return f"    {PRIMITIVES[field['type']]} {field['name']}{initial};"


def header(item, descriptor, digest):
    ns = item["namespace"]
    lines = ["#pragma once", "", "#include <nova/metadata.hpp>", "", f"namespace {ns} {{", "",
             *[f"using metadata::{kind};" for kind in ("Contract", "Mismatch", "Result", "Status")], "",
             f"constexpr uint64_t kTypeGuid = 0x{item['guid']}ULL;",
             "// This copy belongs to the caller. Bind checks against the producer's own copy.",
             "constexpr Contract kContract{", f"    {descriptor['version']}u, 0x{descriptor['signature']}ULL,",
             "    {" + ",\n     ".join(", ".join(f"0x{b:02x}" for b in bytes.fromhex(digest)[i:i+8])
                                        for i in range(0, 32, 8)) + "}};", "",
             "// A token belongs to one context in this linked image. Never pass it to another SDK copy.",
             "struct Context;", "", "struct Token {", "    uint64_t owner = 0;", "    uint32_t slot = 0;",
             "    uint32_t generation = 0;", "};", "", "struct Texture {", "    uint64_t guid = 0;",
             "    uint64_t localId = 0;", "    uint32_t hasLocalId = localId != 0 ? 1u : 0u;", "};", "",
             "struct Definition {", *[field_decl(f) for f in item["fields"]], "};", "",
             "// These checks cover only public flat records, including a mismatched packing mode."]
    for kind, layout in item["records"].items():
        lines.append(f"static_assert(sizeof({kind}) == {layout['size']} && alignof({kind}) == {layout['alignment']});")
        for member in layout["members"]:
            lines.append(f"static_assert(offsetof({kind}, {member['name']}) == {member['offset']});")
    for enum, codes in (("Status", "statusCodes"), ("Mismatch", "mismatchCodes")):
        for key, value in descriptor[codes].items():
            lines.append(f"static_assert(static_cast<uint32_t>({enum}::{key}) == {value});")
    lines.extend(["", "// Serialize calls per context. Tokens expire on destruction. The table is immutable.",
                  "struct Api {"])
    for method in item["methods"]:
        params = ", ".join(method["parameters"])
        lines.append(f"    Result (*{method['name']})({params}) noexcept;")
    lines.extend(["};", "", "[[nodiscard]] Result Bind(const Contract& expected, const Api*& out) noexcept;",
                  "", f"}} // namespace {ns}", ""])
    return "\n".join(lines)


def validation(item):
    lines = []
    for field in item["fields"]:
        kind = field["type"]
        name = pascal(field["name"])
        lines.append(f"[[nodiscard]] constexpr Result Validate{name}({PRIMITIVES[kind]} value) noexcept {{")
        if kind == "Texture":
            lines.extend(["    if (value.guid == 0 || value.hasLocalId > 1 || (!value.hasLocalId && value.localId)) {",
                          f"        return {{Status::Invalid, {field['id']}ULL}};", "    }"])
        elif kind == "float32":
            low, high = (literal(v) for v in field["range"])
            lines.extend([f"    if (!(value >= {low} && value <= {high})) {{",
                          f"        return {{Status::Invalid, {field['id']}ULL}};", "    }"])
        else:
            lines.append("    (void)value;")
        lines.extend(["    return {};", "}", ""])
    lines.append("[[nodiscard]] constexpr Result Validate(const Definition& input) noexcept {")
    for f in item["fields"]:
        lines.extend([f"    if (const Result r = Validate{pascal(f['name'])}(input.{f['name']}); r.status != Status::Ok) {{",
                      "        return r;", "    }"])
    lines.extend(["    return {};", "}", ""])
    return lines


def game_code(item):
    ns = item["namespace"]
    factory = "k" + item["name"] + "Factory"
    body = ["namespace impl {"]
    for method in item["methods"]:
        params = ", ".join(method["parameters"])
        body.append(f"Result {pascal(method['name'])}({params}) noexcept;")
    body.extend(["} // namespace impl", "", f"extern const Api {factory};", ""])
    source = ['#include "provider.hpp"', "#include <nova/modules.hpp>", "", f"namespace {ns} {{", "",
              f"constinit const Api {factory}{{"]
    source.extend(f"    impl::{pascal(m['name'])}," for m in item["methods"])
    source.extend(["};", "", "Result Bind(const Contract& expected, const Api*& out) noexcept {",
                   "    out = nullptr;", "    const Result result = metadata::Compare(expected, kContract);",
                   "    if (result.status != Status::Ok) {", "        return result;", "    }",
                   "    const modules::Table table = modules::SelectedTypes();",
                   "    const modules::Type* type = table.Find(kTypeGuid);",
                   f"    if (table.target != modules::Target::Game || !type || type->As<Api>() != &{factory}) {{",
                   "        return {Status::Unavailable};", "    }", f"    out = &{factory};",
                   "    return {};", "}", "", f"}} // namespace {ns}", ""])
    return body, source


def tool_code(item):
    ns = item["namespace"]
    importer = "k" + item["name"] + "Importer"
    body = ["enum class Kind : uint32_t { Texture, Float32, UInt32 };", "",
            "struct Input {", "    uint64_t field = 0;", "    Kind kind = Kind::Texture;",
            "    Texture texture{};", "    float scalar = 0;", "    uint32_t count = 0;", "};", "",
            "struct Importer {", "    Result (*decode)(const Contract&, const Input*, uint32_t, Definition&) noexcept;",
            "};", "", f"extern const Importer {importer};", ""]
    textures = [f for f in item["fields"] if f["type"] == "Texture"]
    if textures:
        body.extend(["// A null pointer with zero bytes represents an omitted LocalId. An empty string is invalid.",
                     "[[nodiscard]] constexpr Result ParseLocalId(const char* text, size_t size, Texture& out,",
                     f"                                              uint64_t field = {textures[0]['id']}ULL) noexcept {{",
                     "    if (!text && size == 0) {", "        out.localId = 0;", "        out.hasLocalId = 0;",
                     "        return {};", "    }", "    if (!text || !size || size > 20 || (size > 1 && text[0] == '0')) {",
                     "        return {Status::Invalid, field};", "    }", "    uint64_t id = 0;",
                     "    for (size_t i = 0; i < size; ++i) {",
                     "        if (text[i] < '0' || text[i] > '9') {", "            return {Status::Invalid, field};",
                     "        }", "        const uint64_t digit = static_cast<uint64_t>(text[i] - '0');",
                     "        if (id > (UINT64_MAX - digit) / 10) {", "            return {Status::Invalid, field};",
                     "        }", "        id = id * 10 + digit;", "    }", "    out.localId = id;",
                     "    out.hasLocalId = 1;", "    return {};", "}", ""])
    fields = [f for f in item["fields"] if "prefab" in f["permissions"]]
    source = ['#include "provider.hpp"', "", f"namespace {ns} {{", "", "namespace {", "",
              "Result Decode(const Contract& expected, const Input* data, uint32_t count, Definition& out) noexcept {",
              "    const Result check = metadata::Compare(expected, kContract);",
              "    if (check.status != Status::Ok) {", "        return check;", "    }",
              "    if (count && !data) {", "        return {Status::Invalid};", "    }",
              "    Definition value{};"]
    source.extend(f"    bool seen{f['id']} = false;" for f in fields)
    source.extend(["    for (uint32_t i = 0; i < count; ++i) {", "        const Input& entry = data[i];",
                   "        switch (entry.field) {"])
    for f in fields:
        key = f["id"]
        kind, source_name = {"Texture": ("Texture", "texture"), "float32": ("Float32", "scalar"),
                             "uint32": ("UInt32", "count")}[f["type"]]
        source.extend([f"        case {key}ULL:", f"            if (seen{key} || entry.kind != Kind::{kind}) {{",
                       "                return {Status::Invalid, entry.field};", "            }",
                       f"            value.{f['name']} = entry.{source_name};", f"            seen{key} = true;",
                       "            break;"])
    source.extend(["        default:", "            return {Status::Denied, entry.field};", "        }", "    }"])
    for f in fields:
        if f["required"]:
            source.extend([f"    if (!seen{f['id']}) {{", f"        return {{Status::Invalid, {f['id']}ULL}};", "    }"])
    source.extend(["    const Result result = Validate(value);", "    if (result.status == Status::Ok) {",
                   "        out = value;", "    }", "    return result;", "}", "", "} // namespace", "",
                   f"constinit const Importer {importer}{{Decode}};", "", f"}} // namespace {ns}", ""])
    return body, source


def development_code(item, digest):
    ns = "nova::" + item["name"].lower()
    public = [f for f in item["fields"] if not f.get("development")]
    # This adapter exposes Definition as a whole snapshot. Never grant access
    # implicitly if the provider withdraws even one field's inspection right.
    check(all("inspect" in f["permissions"] for f in public), item["name"], "incomplete inspection permissions")
    dev = [f for f in item["fields"] if f.get("development")]
    pending = [f for f in public if "setter" in f]
    header = ["#pragma once", "", f"#include <nova/{item['name'].lower()}.hpp>", "",
              f"namespace {ns} {{", "",
              'constexpr char kDevelopmentDigest[] = "' + digest + '";', "",
              "struct Inspection {", "    Definition value{};"]
    header.extend(f"    {PRIMITIVES[f['type']]} pending{pascal(f['name'])}{{}};" for f in pending)
    header.extend(["    bool dirty = false;", *[field_decl(f) for f in dev], "};", "",
                   "[[nodiscard]] Result Inspect(Context&, Token, Inspection&) noexcept;",
                   "[[nodiscard]] Result Write(Context&, Token, uint64_t field, float value, bool authorized) noexcept;",
                   "", f"}} // namespace {ns}", ""])
    source = ['#include "provider.hpp"', f"#include <nova/{item['name'].lower()}_dev.hpp>", "",
              f"namespace {ns} {{", "",
              "Result Write(Context& context, Token token, uint64_t field, float value, bool authorized) noexcept {",
              "    if (!authorized) {", "        return {Status::Denied, field};", "    }"]
    writable = [f for f in pending if "write" in f["permissions"]]
    if not writable:
        source.extend(["    (void)context;", "    (void)token;", "    (void)value;"])
    for f in writable:
        source.extend([f"    if (field == {f['id']}ULL) {{",
                       f"        return impl::{pascal(f['setter'])}(context, token, value);", "    }"])
    source.extend(["    return {Status::Denied, field};", "}", "", f"}} // namespace {ns}", ""])
    return header, source



def output_paths(types, development):
    # A project can move between case-sensitive and Windows hosts. Reserve
    # both variants of every adapter even while emitting a shipping profile.
    names = set()
    emitted = set()

    def reserve(path, owner, include=True):
        key = path.casefold()
        check(key not in names, owner, f"generated path collision {path}")
        names.add(key)
        if include:
            emitted.add(path)

    for path in ("description.json", "impact.json", "manifest.json"):
        reserve(path, "metadata")
    reserve("development.json", "metadata", development)
    for role in ("game", "tool"):
        for filename in ("plan.json", "provider.hpp", "registry.cpp"):
            reserve(f"{role}/{filename}", role)
    for core in ("frame", "metadata", "modules", "runtime", "services"):
        reserve(f"include/nova/{core}.hpp", "Nova", False)
    for item in types:
        owner = name(item.get("name"), "native adapter")
        stem = owner.lower()
        check(not re.fullmatch(r"con|prn|aux|nul|com[1-9]|lpt[1-9]", stem), owner, "reserved device name")
        reserve(f"include/nova/{stem}.hpp", owner)
        reserve(f"include/nova/{stem}_dev.hpp", owner, development)
        reserve(f"game/{stem}.cpp", owner)
        reserve(f"tool/{stem}.cpp", owner)
        reserve(f"game/{stem}_dev.cpp", owner, development)
    return emitted


def generate(project, history, references, platform, development, source="project", registration_path=None):
    registration = registration_module(registration_path)
    record(project, source, "schema version modules definitions types")
    check(type(project.get("schema")) is int and project["schema"] == 1, source, "unsupported schema")
    number(project.get("version"), source, 2**32)
    roles = ("game", "tool")
    roots = project.get("modules")
    defs = project.get("definitions")
    plans = {role: registration.resolve(project, roots, role, platform) for role in roles}
    owners = {entry["name"]: dict(entry) for entry in defs}
    for provider in owners.values():
        check("types" not in provider, provider["name"], "use the project's explicit type declarations")
        provider["types"] = []
    selected = set(plans["game"]["modules"]) | set(plans["tool"]["modules"])
    types = []
    for i, item in enumerate(array(project.get("types"), source + ".types")):
        where = f"{source}.types[{i}]"
        check(isinstance(item, dict), where, "expected object")
        provider = name(item.get("provider"), where)
        check(provider in owners, where, f"missing provider {provider} for {item.get('name')}")
        if provider not in selected:
            # An omitted provider is still useful in a diagnostic for existing
            # content. Never validate or emit its private fields or methods.
            hint = item.get("guid")
            if isinstance(hint, str) and re.fullmatch("[0-9a-fA-F]{16}", hint):
                owners[provider]["types"].append({"guid": hint.lower(), "name": item.get("name")})
            continue
        current = validate_type(item, where)
        types.append(current)
        ns = "nova::" + current["name"].lower() + "::k" + current["name"]
        owners[provider]["types"].append({"name": current["name"], "guid": current["guid"],
                                         "header": "provider.hpp", "game": ns + "Factory", "tool": ns + "Importer"})
    for owner in owners.values():
        owner["types"].sort(key=lambda t: t["guid"])
    types.sort(key=lambda t: t["guid"])
    refs = []
    for i, ref in enumerate(array(references, "references")):
        loc = f"references[{i}]"
        record(ref, loc, "source field guid name members")
        refs.append({"source": text(ref.get("source"), loc), "field": text(ref.get("field"), loc),
                     "guid": guid(ref.get("guid"), loc), "name": name(ref.get("name"), loc),
                     "members": unique(ref.get("members"), loc)})
    manifest = {"definitions": list(owners.values()), "requires": refs}
    plans = {role: registration.resolve(manifest, roots, role, platform) for role in roles}
    for role, plan in plans.items():
        check(len(plan["types"]) == len(types), source, f"provider unavailable for {role}")
    check(len({t["name"].lower() for t in types}) == len(types), source, "duplicate native type name")
    expected = output_paths(types, development)
    record(history, "history", "types")
    previous = {}
    for old in array(history.get("types"), "history.types"):
        record(old, "history.types", "name guid fields retired")
        key = guid(old.get("guid"), "history")
        check(key not in previous, source, f"duplicate history for {key}")
        previous[key] = old
    impact = []
    for t in types:
        impact.extend(reference_impact(t, previous, refs, source, development))
    descriptor = describe(project, types, plans, platform)
    canonical_text = canonical(descriptor)
    digest = checksum(canonical_text)
    files = {"description.json": canonical_text, "impact.json": canonical({"changes": impact})}
    for item in descriptor["types"]:
        stem = item["name"].lower()
        files[f"include/nova/{stem}.hpp"] = header(item, descriptor, digest)
    for role, plan in plans.items():
        files[f"{role}/plan.json"] = canonical(plan)
        files[f"{role}/registry.cpp"] = registration.render(plan)
        provider = ["#pragma once", ""]
        for item in descriptor["types"]:
            stem = item["name"].lower()
            body, code = game_code(item) if role == "game" else tool_code(item)
            provider.extend([f"#include <nova/{stem}.hpp>", "", f"namespace {item['namespace']} {{", "",
                             *validation(item), *body, f"}} // namespace {item['namespace']}", ""])
            files[f"{role}/{stem}.cpp"] = "\n".join(code)
        files[f"{role}/provider.hpp"] = "\n".join(provider)
    if development:
        files["development.json"] = canonical({
            "digest": digest, "version": descriptor["version"], "types": types,
            "operations": [
                {"name": "Inspect", "parameters": ["Context&", "Token", "Inspection&"], "result": "Result",
                 "permission": "inspect", "phase": "active", "noexcept": True,
                 "effect": "Copy a local inspection snapshot", "failure": "Stale leaves output unchanged"},
                {"name": "Write", "parameters": ["Context&", "Token", "uint64_t", "float", "bool"],
                 "result": "Result", "phase": "active", "noexcept": True, "permission": "write",
                 "effect": "Authorized caller stages the selected field through its declared setter",
                 "failure": "Denied, Invalid or Stale leaves pending, visible and dirty state unchanged"}]})
        for item in types:
            stem = item["name"].lower()
            dev_header, code = development_code(item, checksum(files["development.json"]))
            files[f"include/nova/{stem}_dev.hpp"] = "\n".join(dev_header)
            files[f"game/{stem}_dev.cpp"] = "\n".join(code)
    files["manifest.json"] = canonical({"digest": digest, "signature": descriptor["signature"],
                                        "version": descriptor["version"], "development": development,
                                        "generated": {k: checksum(v) for k, v in files.items()}})
    check(expected == set(files), source, "generated output inventory mismatch")
    return files


def checked_inventory(directory):
    """Only replace a complete, unmodified generation in a dedicated directory."""
    check(directory.is_dir() and not directory.is_symlink(), directory, "expected a plain output directory")
    check(directory.resolve() == directory.absolute(), directory, "redirected output directory")
    files = {}
    folders = set()
    todo = [directory]
    while todo:
        for entry in todo.pop().iterdir():
            info = entry.lstat()
            rel = entry.relative_to(directory).as_posix()
            check(not entry.is_symlink() and not (getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT)
                  and entry.resolve().is_relative_to(directory), entry, "redirected output path")
            if entry.is_dir():
                check(rel in {"tool", "game", "include", "include/nova"}, entry, "unexpected directory")
                folders.add(rel)
                todo.append(entry)
            else:
                check(stat.S_ISREG(info.st_mode) and info.st_mode & stat.S_IWRITE, entry, "not a writable regular file")
                files[rel] = sha256(entry.read_bytes()).hexdigest()
    if not files and not folders:
        return {}
    manifest = directory / "manifest.json"
    check("manifest.json" in files and "description.json" in files, directory, "unmanaged output; use a new directory")
    meta = record(read(manifest), manifest, "digest signature version development generated")
    check(type(meta.get("development")) is bool and isinstance(meta.get("generated"), dict), manifest, "invalid manifest")
    check(checksum(canonical(meta)) == files["manifest.json"], manifest, "modified manifest")
    desc = read(directory / "description.json")
    check(isinstance(desc, dict) and isinstance(desc.get("types"), list)
          and all(isinstance(t, dict) for t in desc["types"]), directory, "invalid description")
    expected = output_paths(desc["types"], meta["development"])
    parents = {str(p) for rel in expected for p in Path(rel).parents if str(p) != "."}
    check({Path(p).as_posix() for p in parents} == folders and set(files) == expected,
          directory, "stale or unrelated files; preserve them and use a new directory")
    check(meta["generated"] == {k: v for k, v in files.items() if k != "manifest.json"}
          and meta.get("digest") == files["description.json"] and meta.get("version") == desc.get("version")
          and meta.get("signature") == desc.get("signature"), directory, "modified output; use a new directory")
    return files


def publish(directory, files):
    """Stage beside the output. If the second rename fails, restore the previous generation."""
    output = directory.absolute()
    check(output.name and output.resolve() == output and not output.is_symlink(), output, "invalid output directory")
    output.parent.mkdir(exist_ok=True, parents=True)
    prior = checked_inventory(output) if output.exists() else None
    wanted = {path: checksum(content) for path, content in files.items()}
    if prior == wanted:
        return
    tmp = tempfile.TemporaryDirectory(dir=output.parent, prefix=f".{output.name}-")
    try:
        stage = Path(tmp.name).resolve()
        candidate = stage / "candidate"
        for path, content in files.items():
            target = candidate / path
            target.parent.mkdir(exist_ok=True, parents=True)
            target.write_bytes(content.encode("utf-8"))
        check(checked_inventory(candidate) == wanted, candidate, "incomplete candidate")
        # Keep the backup outside the temporary tree in case restoring it also
        # fails (e.g. a sharing violation). Never clean up a failed rollback.
        backup = stage.with_name(stage.name + "-previous")
        if prior is not None:
            check(not backup.exists() and checked_inventory(output) == prior, output, "concurrent modification")
            output.rename(backup)
        try:
            candidate.rename(output)
        except OSError:
            if prior is not None:
                try:
                    backup.rename(output)
                except OSError as exc:
                    raise OSError(f"restore failed, previous output saved in {backup}: {exc}") from exc
            raise
        # The candidate is now committed. A cleanup failure can leave a sibling
        # backup for diagnosis but must never report the publication as failed.
        if prior is not None:
            try:
                check(backup.resolve().parent == output.parent and checked_inventory(backup) == prior,
                      backup, "unexpected change, previous generation preserved")
                shutil.rmtree(backup)
            except (OSError, ValueError) as exc:
                print(f"warning: output committed, cannot retire {backup}: {exc}", file=sys.stderr)
    finally:
        try:
            tmp.cleanup()
        except OSError as exc:
            print(f"warning: cannot remove temporary directory {tmp.name}: {exc}", file=sys.stderr)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("project", "history", "references", "out"):
        parser.add_argument("--" + flag, type=Path, required=True)
    parser.add_argument("--platform", required=True)
    parser.add_argument("--registration", type=Path, help="Installed NovaModules_GENERATOR")
    parser.add_argument("--development", action="store_true")
    args = parser.parse_args()
    try:
        files = generate(read(args.project), read(args.history), read(args.references),
                         args.platform, args.development, args.project.name, args.registration)
        # Finish validation and rendering before writing any file. A failed
        # candidate must leave the previous successfully generated set usable.
        publish(args.out, files)
        print(files["manifest.json"].strip())
        return 0
    except (OSError, ValueError, RecursionError) as exc:
        print(f"{args.project} ({args.history}, {args.references}): {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
