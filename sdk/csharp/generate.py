"""Generate the language transport and typed C# values from installed public metadata."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import sys


C_TYPES = {"void": "void", "u8": "uint8_t", "u32": "uint32_t", "u64": "uint64_t", "f32": "float"}
CS_TYPES = {"void": "void", "u8": "byte", "u32": "uint", "u64": "ulong", "f32": "float"}
METHODS = {
    "open": ["Context*&"],
    "close": ["Context*&"],
    "create": ["Context&", "const Definition&", "Token&"],
    "setOpacity": ["Context&", "Token", "float"],
    "commit": ["Context&", "Token"],
    "read": ["Context&", "Token", "Definition&"],
    "destroy": ["Context&", "Token"],
}


def unique(pairs):
    result = {}
    for name, value in pairs:
        if name in result:
            raise ValueError(f"duplicate key {name!r}")
        result[name] = value
    return result


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def read(path):
    data = path.read_bytes()
    return json.loads(data.decode("utf-8"), object_pairs_hook=unique,
                      parse_constant=lambda s: require(False, f"invalid number {s}")), hashlib.sha256(data).hexdigest()


def check_transport_type(obj, desc):
    require((obj["name"], obj["provider"], obj["guid"], obj["namespace"]) ==
            ("Halo", "Glow", "a001002003004005", "nova::halo"), "wrong public type")
    require("Glow" in desc["targets"]["game"], "missing game provider")
    fields = obj["fields"]
    require([(x["stableId"], x["name"], x["type"]) for x in fields] ==
            [("1", "texture", "Texture"), ("2", "opacity", "float32")], "unsupported public field table")
    retired = obj["retiredIds"]
    require(len(set(retired)) == len(retired) and "4" in retired, "invalid retirement history")
    for value in retired:
        require(re.fullmatch("[1-9][0-9]*", value) and int(value) < 2**64, "invalid retired field ID")
    for field in fields:
        require(field["stableId"] not in retired and str(field["id"]) == field["stableId"] and
                not field.get("development", False), f"retired or private field {field['name']}")
    require(fields[0]["required"] is True and fields[1]["required"] is False and
            fields[0]["permissions"] == ["create", "prefab", "read"] and
            fields[1]["permissions"] == ["create", "prefab", "read", "update"] and
            fields[1]["setter"] == "setOpacity" and fields[1]["finite"] is True and
            fields[1]["range"] == [0.0, 1.0] and fields[1]["default"] == 1.0 and
            all(type(number) in (float, int) for number in [*fields[1]["range"], fields[1]["default"]]),
            "unsupported field semantics")
    require(len(obj["methods"]) == len(METHODS), "incomplete Halo API")
    for index, (method, name) in enumerate(zip(obj["methods"], METHODS), 1):
        phase = {"open": "setup", "close": "shutdown"}.get(name, "active")
        require(method["name"] == name and method["parameters"] == METHODS[name] and
                method["result"] == "Result" and method["permissions"] == ["call"] and
                method["phase"] == phase and
                method["noexcept"] is True and method["stableId"] == str(index) == str(method["id"]),
                f"unsupported signature for {name}")


def check_halo(desc, platform, statuses, types_only=False):
    # The installed public type format shares status codes across providers.
    # Restrict only the historical transport to the sample provider.
    contract_name = "project" if types_only else "Halo"
    for name in ("schema", "generator", "version"):
        limit = 2**32 if types_only and name == "version" else 2
        require(type(desc[name]) is int and 0 < desc[name] < limit, f"unsupported {contract_name} {name}")
    require(desc["platform"] == platform, "target platform mismatch")
    require(re.fullmatch("[0-9a-f]{16}", desc["signature"]), f"invalid {contract_name} signature")
    require(isinstance(desc["types"], list) and desc["types"], "missing public types")
    require(isinstance(desc["targets"]["game"], list), "invalid game providers")
    if not types_only:
        halo = [obj for obj in desc["types"] if obj["name"] == "Halo"]
        require(len(halo) == 1, "expected one public Halo type for the transport")
        check_transport_type(halo[0], desc)
    names = "Ok Invalid Stale Conflict Capacity Denied Incompatible Failed Pending Unsupported Unavailable Cancelled"
    require(desc["statusCodes"] == {name: i for i, name in enumerate(names.split())} and
            all(type(code) is int for code in desc["statusCodes"].values()) and
            set(desc["statusCodes"]) <= set(statuses), f"unmapped {contract_name} status")
    require(desc["mismatchCodes"] == {"None": 0, "Version": 1, "Signature": 2, "Digest": 3},
            f"unmapped {contract_name} mismatch")
    require(all(type(code) is int for code in desc["mismatchCodes"].values()), "invalid mismatch code")
    # Verify the installed schema's own signature independently of the full
    # file digest. The native record layouts are inputs to that signature,
    # never the source of the C# transfer layout.
    signatures = []
    for obj in desc["types"]:
        methods = [{k: m[k] for k in ("id", "name", "parameters", "result", "noexcept")} for m in obj["methods"]]
        signatures.append({"guid": obj["guid"], "records": obj["records"], "methods": methods})
    contract = {"types": signatures,
                "statusCodes": desc["statusCodes"], "mismatchCodes": desc["mismatchCodes"]}
    canonical = json.dumps(contract, sort_keys=True, ensure_ascii=False, allow_nan=False, separators=(",", ":"))
    actual = hashlib.sha256((canonical + "\n").encode("utf-8")).hexdigest()[:16]
    require(actual == desc["signature"], f"{contract_name} layout or signature mismatch")
    require(len({t["guid"] for t in desc["types"]}) == len(desc["types"]), "duplicate type GUID")
    require(len({t["name"].lower() for t in desc["types"]}) == len(desc["types"]), "duplicate type name")
    for obj in desc["types"]:
        check_definition(obj, desc["targets"]["game"])


PROJECT_TYPES = {"Texture": ("Texture", "Texture"), "float32": ("float", "float"), "uint32": ("uint", "uint32_t")}


def identifier(name):
    require(re.fullmatch("[A-Za-z][A-Za-z0-9_]*", name), f"invalid project identifier {name!r}")
    return name[:1].upper() + name[1:]


def number32(value):
    require(type(value) in (int, float), "expected numeric float32")
    rounded = struct.unpack("<f", struct.pack("<f", value))[0]
    require(float("-inf") < rounded < float("inf"), "nonfinite float32")
    return rounded


def check_definition(obj, providers):
    identifier(obj["name"])
    identifier(obj["provider"])
    require(obj["provider"] in providers, "missing game provider")
    require(re.fullmatch("[0-9a-f]{16}", obj["guid"]) and int(obj["guid"], 16), "invalid type GUID")
    require(obj["namespace"] == "nova::" + obj["name"].lower(), "invalid type namespace")
    retired = obj["retiredIds"]
    require(isinstance(retired, list) and len(set(retired)) == len(retired) and
            all(re.fullmatch("[1-9][0-9]*", v) and int(v) < 2**64 for v in retired), "invalid retirement history")
    for group in ("methods", "fields"):
        ids, names = set(), set()
        require(isinstance(obj[group], list) and obj[group], f"missing {group}")
        for item in obj[group]:
            name = identifier(item["name"])
            key = item["id"]
            require(type(key) is int and 0 < key < 2**64 and item["stableId"] == str(key), "invalid stable ID")
            require(key not in ids and name not in names, f"duplicate {group} ID or name")
            ids.add(key)
            names.add(name)
    methods = {m["name"]: m for m in obj["methods"]}
    for method in methods.values():
        require(method["permissions"] == ["call"] and method["noexcept"] is True and
                method["result"] == "Result" and method["phase"] in ("setup", "active", "shutdown") and
                isinstance(method["parameters"], list) and set(method["parameters"]) <=
                {"Context*&", "Context&", "Token", "Token&", "const Definition&", "Definition&",
                 "float", "uint32_t", "Texture"}, "invalid project method")
    check_fields(obj, methods)


def check_fields(obj, methods):
    members = []
    names = set()
    for field in obj["fields"]:
        aliases = field.get("aliases", [])
        require(isinstance(aliases, list), "invalid project field aliases")
        for name in (field["name"], *aliases):
            identifier(name)
            require(name not in names, "duplicate field name or alias")
            names.add(name)
        kind = field["type"]
        require(kind in PROJECT_TYPES, f"unsupported field type {kind}")
        require(field["stableId"] not in obj["retiredIds"] and field.get("development", False) is False and
                field.get("direction", "inout") == "inout", "retired or private project field")
        perms = field["permissions"]
        require(isinstance(perms, list) and sorted(set(perms)) == perms and
                {"create", "read"} <= set(perms) <= {"create", "read", "prefab", "update"} and
                ("update" in perms) == ("setter" in field), "invalid project field permissions")
        native = PROJECT_TYPES[kind][1]
        members.append((field["name"], native))
        if "setter" in field:
            setter = methods.get(field["setter"])
            require(setter and setter["phase"] == "active" and
                    setter["parameters"] == ["Context&", "Token", native], "invalid project setter")
        require(field["required"] is ("default" not in field), "invalid project field default")
        if kind == "float32":
            bounds = field["range"]
            require(field["finite"] is True and isinstance(bounds, list) and len(bounds) == 2,
                    "invalid project float range")
            low, high = map(number32, bounds)
            require(low <= high and bounds[0] <= bounds[1], "invalid project float range")
            if not field["required"]:
                require(low <= number32(field["default"]) <= high and
                        bounds[0] <= field["default"] <= bounds[1], "invalid project float default")
        else:
            require(not {"range", "finite"}.intersection(field), "invalid field constraints")
            if kind == "Texture":
                require(field["required"] and "setter" not in field, "invalid project texture")
            elif not field["required"]:
                require(type(field["default"]) is int and 0 <= field["default"] < 2**32, "invalid uint32 default")
    require(members == [(m["name"], m["type"]) for m in obj["records"]["Definition"]["members"]],
            "project field layout mismatch")


def upper(name):
    return re.sub(r"(?<!^)([A-Z])", r"_\1", name).upper()


def macro(name):
    return "NOVA_LANG_" + upper(name)


def fn_type(name):
    return "NovaLang" + name[0].upper() + name[1:] + "Fn"


def native_type(spec, abi, managed):
    types = CS_TYPES if managed else C_TYPES
    base = spec.removeprefix("const ").removesuffix("*")
    require(base in types or base in abi["records"], f"unknown type {spec}")
    name = types.get(base, "NovaLang" + base)
    require(spec in (base, base + "*", "const " + base + "*"), f"invalid type {spec}")
    return ("" if managed or not spec.startswith("const ") else "const ") + name + ("*" if spec.endswith("*") else "")


def members(abi, kind, managed):
    for field, typ in abi["records"][kind].items():
        yield field, native_type(typ, abi, managed)
    for field, sig in abi["functions"].get(kind, {}).items():
        if managed:
            args = ", ".join(native_type(t, abi, True) for t in sig[1:] + sig[:1])
            yield field, f"delegate* unmanaged[Cdecl]<{args}>"
        else:
            yield field, fn_type(field)


def layout(abi, manifest, managed):
    # The two consumers derive every width and offset from their own compiler.
    yield "Version" if managed else "NOVA_LANG_VERSION"
    yield "WordCount" if managed else "NOVA_LANG_WORD_COUNT"
    yield "(uint)sizeof(void*)" if managed else "sizeof(void*)"
    yield "BitConverter.IsLittleEndian ? 1u : 2u" if managed else "(*(const unsigned char*)&order == 1u ? 1u : 2u)"
    yield "1u"  # cdecl
    yield f"{abi['runtimeVersion']}u"
    # Reserve the same prefix for both transports. Zero identifies a build
    # without a description. Older layout probes provide only the sample keys.
    prefix = "halo" if "haloVersion" in manifest else "description"
    yield f"{manifest[prefix + 'Version']}u"
    signature = int(manifest[prefix + "Signature"], 16)
    yield f"0x{signature & 0xffffffff:08x}u"
    yield f"0x{signature >> 32:08x}u"
    for name in (prefix + "Digest", "abiDigest", "buildId"):
        for word in struct.unpack("<8I", bytes.fromhex(manifest[name])):
            yield f"0x{word:08x}u"
    for name in abi["statusCodes"]:
        yield f"(uint)NovaLangStatus.{name}" if managed else macro(name)
    for kind in abi["records"]:
        typename = "NovaLang" + kind
        probe = "local" + kind
        yield ("(uint)" if managed else "") + f"sizeof({typename})"
        yield f"Distance(&{probe}, &{probe}.value)" if managed else f"offsetof({typename}Alignment, value)"
        for field, _ in members(abi, kind, managed):
            if managed:
                ptr = f"&{probe}.value.{field}"
                yield f"Distance(&{probe}.value, {ptr})"
                yield f"Distance({ptr}, {ptr} + 1)"
            else:
                yield f"offsetof({typename}, {field})"
                yield f"sizeof((({typename}*)0)->{field})"


def c_header(abi, manifest):
    words = list(layout(abi, manifest, False))
    lines = [
        "/* Generated C99. Input views last only through synchronous return.",
        "   Use independent result storage and disjoint, accessible byte ranges.",
        "   The application thread owns all calls except postCompletion. */",
        "#ifndef NOVA_LANGUAGE_H", "#define NOVA_LANGUAGE_H",
        "#include <stddef.h>", "#include <stdint.h>", "",
        "#ifdef _WIN32", "#define NOVA_LANG_CALL __cdecl", "#else", "#define NOVA_LANG_CALL", "#endif",
        "#ifdef __cplusplus", 'extern "C" {', "#endif", "",
        f"#define NOVA_LANG_VERSION {abi['abiVersion']}u",
        f"#define NOVA_LANG_RUNTIME_VERSION {abi['runtimeVersion']}u",
        f"#define NOVA_LANG_WORD_COUNT {len(words)}u",
    ]
    if "haloVersion" in manifest:
        digest = ", ".join(f"0x{x:02x}" for x in bytes.fromhex(manifest["haloDigest"]))
        lines.extend([f"#define NOVA_LANG_HALO_VERSION {manifest['haloVersion']}u",
                      f"#define NOVA_LANG_HALO_SIGNATURE UINT64_C(0x{manifest['haloSignature']})",
                      "#define NOVA_LANG_HALO_DIGEST_BYTES {" + digest + "}"])
    lines.extend([f'#define NOVA_LANG_BUILD_ID "{manifest["buildId"]}"', ""])
    for name, code in abi["statusCodes"].items():
        lines.append(f"#define {macro(name)} {code}u")
    for kind in abi["records"]:
        typename = "NovaLang" + kind
        lines.append("")
        for field, (result, *params) in abi["functions"].get(kind, {}).items():
            args = ", ".join(native_type(t, abi, False) for t in params)
            lines.append(f"typedef {native_type(result, abi, False)} (NOVA_LANG_CALL *{fn_type(field)})({args});")
        lines.append(f"typedef struct {typename} {{")
        for field, typ in members(abi, kind, False):
            lines.append(f"    {typ} {field};")
        lines.append(f"}} {typename};")
        lines.append(f"typedef struct {typename}Alignment {{ uint8_t pad; {typename} value; }} {typename}Alignment;")
    bind_args = "const uint32_t* words, uint32_t count, const NovaLangApi** outApi, uint32_t* badWord"
    lines.extend([
        "", f"typedef uint32_t (NOVA_LANG_CALL *NovaLangBindFn)({bind_args});",
        "typedef uint32_t (NOVA_LANG_CALL *NovaLangEntryFn)(NovaLangBindFn, NovaLangGame*);",
        "/* Bind before creating any instance. Success returns a borrowed immutable table. */",
        f"uint32_t NOVA_LANG_CALL NovaLangBind({bind_args});", "",
        "static inline uint32_t NovaLangLayout(uint32_t* words, uint32_t capacity) {",
        "    const uint16_t order = 1u;",
        "    if (!words || capacity < NOVA_LANG_WORD_COUNT) { return NOVA_LANG_WORD_COUNT; }",
    ])
    lines.extend(f"    words[{i}] = (uint32_t)({word});" for i, word in enumerate(words))
    lines.extend(["    return NOVA_LANG_WORD_COUNT;", "}", "#ifdef __cplusplus", "}", "#endif", "#endif", ""])
    return "\n".join(lines)

def cs_source(abi, manifest):
    words = list(layout(abi, manifest, True))
    lines = [
        "// <auto-generated/>", "using System;", "using System.Runtime.InteropServices;",
        "", "namespace Nova.Language;", "", "public enum NovaLangStatus : uint", "{",
    ]
    lines.extend(f"    {name} = {code}," for name, code in abi["statusCodes"].items())
    lines.append("}")
    for kind in abi["records"]:
        lines.extend(["", "[StructLayout(LayoutKind.Sequential)]", f"public unsafe struct NovaLang{kind}", "{"])
        for field, typ in members(abi, kind, True):
            lines.append(f"    public {typ} {field};")
        lines.append("}")
    lines.extend([
        "", "public static unsafe class Native", "{",
        f"    public const uint Version = {abi['abiVersion']}u;",
        f"    public const uint WordCount = {len(words)}u;",
        f'    public const string BuildId = "{manifest["buildId"]}";',
        "    private static uint Distance(void* a, void* b) => (uint)((byte*)b - (byte*)a);", "",
    ])
    for kind in abi["records"]:
        lines.extend(["    [StructLayout(LayoutKind.Sequential)]",
                      f"    private struct Probe{kind} {{ public byte pad; public NovaLang{kind} value; }}"])
    lines.extend(["", "    public static uint[] Layout()", "    {"])
    lines.extend(f"        Probe{kind} local{kind} = default;" for kind in abi["records"])
    lines.extend(["        return new uint[]", "        {"])
    lines.extend(f"            {word}," for word in words)
    lines.extend([
        "        };", "    }", "",
        "    public static uint Bind(nint entry, out nint api, out uint badWord)", "    {",
        "        api = 0;",
        "        badWord = uint.MaxValue;",
        "        if (entry == 0) return (uint)NovaLangStatus.Invalid;",
        "        var bind = (delegate* unmanaged[Cdecl]<uint*, uint, NovaLangApi**, uint*, uint>)entry;",
        "        NovaLangApi* table = null;",
        "        uint first = uint.MaxValue;",
        "        uint status;",
        "        fixed (uint* words = Layout()) status = bind(words, WordCount, &table, &first);",
        "        badWord = first;",
        "        if (status != 0) return status;",
        "        if (table == null || table->version != Version || table->bytes != sizeof(NovaLangApi) ||",
    ])
    missing = [f"            table->{f} == null" for f in abi["functions"]["Api"]]
    lines.extend([" ||\n".join(missing) + ") return (uint)NovaLangStatus.Incompatible;",
                  "        api = (nint)table;", "        return 0;", "    }", "}", ""])
    return "\n".join(lines)


def field_check(field, arg):
    if field["type"] == "Texture":
        return f"{arg}.Guid != 0"
    if field["type"] == "float32":
        lo, hi = map(number32, field["range"])
        return f"{arg} >= {lo!r}f && {arg} <= {hi!r}f"
    return None


def cs_definition(obj):
    # These are detached, validated values. They have no native object addresses,
    # marshalled layout, or ownership. A project bridge implements live methods.
    name = identifier(obj["name"]) + "Definition"
    fields = obj["fields"]
    lines = [
        "", f"    public struct {name}", "    {",
        f'        public const ulong TypeGuid = 0x{obj["guid"]}UL;',
        f'        public const string Provider = "{obj["provider"]}";',
        "        public bool IsCreated { get; private set; }",
    ]
    params, guards, assignments, updates = [], [], [], []
    for field in sorted(fields, key=lambda f: not f["required"]):
        suffix = identifier(field["name"])
        arg = "input" + suffix
        kind = field["type"]
        typ = PROJECT_TYPES[kind][0]
        require(name not in ("Field" + suffix, "Id" + suffix, "TrySet" + suffix), "project member name collision")
        lines.append(f'        public const ulong Id{suffix} = {field["stableId"]}UL;')
        lines.append(f"        public {typ} Field{suffix} {{ get; private set; }}")
        default = ""
        if not field["required"]:
            value = field["default"]
            default = f" = {number32(value)!r}f" if kind == "float32" else f" = {value}u"
        params.append(f"{typ} {arg}{default}")
        check = field_check(field, arg)
        if check:
            guards.append(f"            if (!({check})) {{ invalidField = Id{suffix}; return false; }}")
        assignments.append(f"                Field{suffix} = {arg},")
        if "update" in field["permissions"]:
            valid = field_check(field, "value")
            guard = "!IsCreated" + (f" || !({valid})" if valid else "")
            updates.extend(["", f"        public bool TrySet{suffix}({typ} value)", "        {",
                            f"            if ({guard}) return false;", f"            Field{suffix} = value;",
                            "            return true;", "        }"])
    lines.extend(["", f"        public static bool TryCreate(ref {name} destination, out ulong invalidField,",
                  "            " + ",\n            ".join(params) + ")", "        {", *guards,
                  f"            destination = new {name}", "            {", "                IsCreated = true,",
                  *assignments, "            };", "            invalidField = 0;", "            return true;",
                  "        }", *updates, "    }"])
    return lines


def cs_project(types, digest, build_id):
    lines = [
        "", "/// <summary>Project-owned values. Changes are local until submitted via a project bridge.</summary>",
        "public static class ProjectTypes", "{",
        f'    public const string DescriptionDigest = "{digest}";',
        f'    public const string BuildId = "{build_id}";',
        "    public readonly record struct Texture(ulong Guid, ulong? LocalId = null);",
    ]
    for obj in types:
        lines.extend(cs_definition(obj))
    lines.extend(["}", ""])
    return "\n".join(lines)


def generic_wrapper():
    # A relocated general SDK already has a trimmed wrapper.
    source = Path(__file__).with_name("Nova.Language.cs").read_text(encoding="utf-8")
    output = []
    skipping = False
    for line in source.splitlines(keepends=True):
        marker = line.strip()
        if marker == "// <nova-halo>":
            require(not skipping, "nested optional wrapper")
            skipping = True
        elif marker == "// </nova-halo>":
            require(skipping, "unexpected optional wrapper end")
            skipping = False
        elif not skipping:
            output.append(line)
    require(not skipping, "unterminated optional wrapper")
    result = "".join(output)
    require("halo" not in result.lower(), "unmarked optional wrapper reference")
    return result


def generic_abi(abi):
    # Preserve slot order in both language layouts. A core-only schema
    # installed in a standalone SDK must reproduce itself byte for byte.
    records = abi["records"]
    api = abi["functions"]["Api"]
    for key in ("HaloToken", "HaloDefinition", "HaloResult"):
        records.pop(key, None)
    for key in ("haloCreate", "haloSetOpacity", "haloCommit", "haloRead", "haloDestroy"):
        api.pop(key, None)
    require(list(records) == ["Scope", "Request", "Batch", "Text", "Result", "TextResult", "Api", "Game"],
            "unsupported core records")
    require(list(api) == ["batch", "copyUtf8", "beginRequest", "cancelRequest", "postCompletion", "requestStop"],
            "unsupported core API table")
    require(list(abi["functions"]["Game"]) == ["start", "frame", "stop", "deliver", "settle"],
            "unsupported game table")
    return json.dumps(abi, indent=2) + "\n"


def generate(args):
    abi, abi_digest = read(args.abi)
    types_only = getattr(args, "types_only", False)
    generic = getattr(args, "no_halo", False)
    require(not (types_only and generic), "choose either standalone types or the general transport")
    require(re.fullmatch("[0-9a-f]{64}", args.build_id), "invalid build ID")
    if generic:
        require(args.platform in ("windows", "web", "android", "ios"), "unsupported target platform")
        require(args.out.resolve() != Path(__file__).resolve().parent, "use a separate transport output directory")
    if generic and args.description is None and args.digest is None:
        desc, digest = {"version": 0, "signature": "0" * 16, "types": []}, "0" * 64
    else:
        require(args.description is not None and args.digest is not None, "--description and --digest are required together")
        desc, digest = read(args.description)
        require(digest == args.digest, "project digest mismatch" if types_only or generic else "Halo digest mismatch")
    require(type(abi["abiVersion"]) is int and abi["abiVersion"] == 1 and
            type(abi["runtimeVersion"]) is int and abi["runtimeVersion"] == 2 and abi["callConvention"] == "cdecl",
            "unsupported transport version or calling convention")
    require(list(abi["statusCodes"].values()) == list(range(17)) and
            all(type(value) is int for value in abi["statusCodes"].values()), "invalid status values")
    for name in abi["statusCodes"]:
        require(re.fullmatch("[A-Z][A-Za-z0-9]*", name), "invalid status name")
    for kind, fields in abi["records"].items():
        require(re.fullmatch("[A-Z][A-Za-z0-9]*", kind), "invalid public record")
        functions = abi["functions"].get(kind, {})
        require(not set(fields).intersection(functions), f"duplicate {kind} field")
        for key in (*fields, *functions):
            require(re.fullmatch("[a-z][A-Za-z0-9]*", key), f"invalid {kind} field")
    require(set(abi["functions"]) == {"Api", "Game"} <= abi["records"].keys(), "missing function table")
    if args.description is not None:
        check_halo(desc, args.platform, abi["statusCodes"], types_only=types_only or generic)
    if generic:
        abi_text = generic_abi(abi)
        abi_digest = hashlib.sha256(abi_text.encode("utf-8")).hexdigest()
    types = desc["types"]
    manifest = dict(schema=1, platform=args.platform, buildId=args.build_id, abiDigest=abi_digest,
                    descriptionVersion=desc["version"], descriptionSignature=desc["signature"],
                    descriptionDigest=digest, types=[{k: obj[k] for k in ("name", "provider", "guid", "fields")}
                                                     for obj in types])
    if types_only:
        files = {"Nova.Project.g.cs": "// <auto-generated/>\nnamespace Nova.Language;\n" +
                 cs_project(types, digest, args.build_id),
                 "project-manifest.json": json.dumps(manifest, indent=2) + "\n"}
    else:
        manifest.update(abi)
        if not generic:
            require("haloCreate" in abi["functions"]["Api"], "this ABI does not include the Halo transport")
            halo = next(obj for obj in types if obj["name"] == "Halo")
            manifest.update(haloVersion=desc["version"], haloSignature=desc["signature"], haloDigest=digest,
                            typeGuid=halo["guid"])
            types = [obj for obj in types if obj is not halo]
        source = cs_source(abi, manifest)
        if types:
            source += cs_project(types, digest, args.build_id)
        files = {"include/nova/language.h": c_header(abi, manifest),
                 "Nova.Language.g.cs": source,
                 "manifest.json": json.dumps(manifest, indent=2) + "\n"}
        if generic:
            files.update({"abi.json": abi_text, "Nova.Language.cs": generic_wrapper()})
    for name, text in files.items():
        path = args.out / name
        path.parent.mkdir(parents=True, exist_ok=True)
        if not path.is_file() or path.read_bytes() != text.encode("utf-8"):
            path.write_text(text, encoding="utf-8", newline="\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--types-only", action="store_true",
                      help="emit standalone Nova.Project.g.cs and project-manifest.json without the Halo transport")
    mode.add_argument("--no-halo", action="store_true",
                      help="emit a core SDK without sample APIs, optionally with project types")
    parser.add_argument("--abi", type=Path, default=Path(__file__).with_name("abi.json"))
    parser.add_argument("--description", type=Path, help="public LBTYPE description.json")
    parser.add_argument("--out", required=True, type=Path, help="output directory for this contract")
    parser.add_argument("--platform", required=True, help="target platform in the public description")
    parser.add_argument("--digest", help="description digest from the LBTYPE manifest")
    parser.add_argument("--build-id", required=True, help="build identity as 64 lowercase hex digits")
    args = parser.parse_args()
    try:
        generate(args)
    except (ValueError, TypeError, KeyError, OSError, IndexError, AttributeError, OverflowError, struct.error) as error:
        print(f"language generation failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
