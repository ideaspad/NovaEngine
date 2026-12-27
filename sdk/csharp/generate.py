"""Generate the C99 and C# views of a single installed Halo contract."""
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


def check_halo(desc, platform, statuses):
    for name in ("schema", "generator", "version"):
        require(type(desc[name]) is int and desc[name] == 1, f"unsupported Halo {name}")
    require(desc["platform"] == platform, "target platform mismatch")
    require(re.fullmatch("[0-9a-f]{16}", desc["signature"]), "invalid Halo signature")
    require(len(desc["types"]) == 1, "expected one public Halo type")
    obj = desc["types"][0]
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
    names = "Ok Invalid Stale Conflict Capacity Denied Incompatible Failed Pending Unsupported Unavailable Cancelled"
    require(desc["statusCodes"] == {name: i for i, name in enumerate(names.split())} and
            set(desc["statusCodes"]) <= set(statuses), "unmapped Halo status")
    require(desc["mismatchCodes"] == {"None": 0, "Version": 1, "Signature": 2, "Digest": 3},
            "unmapped Halo mismatch")
    # Verify the installed schema's own signature independently of the full
    # file digest. The native record layouts are inputs to that signature,
    # never the source of the C# transfer layout.
    signatures = [{k: m[k] for k in ("id", "name", "parameters", "result", "noexcept")} for m in obj["methods"]]
    contract = {"types": [{"guid": obj["guid"], "records": obj["records"], "methods": signatures}],
                "statusCodes": desc["statusCodes"], "mismatchCodes": desc["mismatchCodes"]}
    canonical = json.dumps(contract, sort_keys=True, ensure_ascii=False, allow_nan=False, separators=(",", ":"))
    actual = hashlib.sha256((canonical + "\n").encode("utf-8")).hexdigest()[:16]
    require(actual == desc["signature"], "Halo layout or signature mismatch")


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
    yield f"{manifest['haloVersion']}u"
    signature = int(manifest["haloSignature"], 16)
    yield f"0x{signature & 0xffffffff:08x}u"
    yield f"0x{signature >> 32:08x}u"
    for name in ("haloDigest", "abiDigest", "buildId"):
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
        f"#define NOVA_LANG_HALO_VERSION {manifest['haloVersion']}u",
        f"#define NOVA_LANG_HALO_SIGNATURE UINT64_C(0x{manifest['haloSignature']})",
        "#define NOVA_LANG_HALO_DIGEST_BYTES {" + ", ".join(f"0x{x:02x}" for x in bytes.fromhex(manifest["haloDigest"])) + "}",
        f'#define NOVA_LANG_BUILD_ID "{manifest["buildId"]}"', "",
    ]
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


def generate(args):
    abi, abi_digest = read(args.abi)
    desc, halo_digest = read(args.description)
    require(re.fullmatch("[0-9a-f]{64}", args.build_id), "invalid build ID")
    require(halo_digest == args.digest, "Halo digest mismatch")
    require(abi["abiVersion"] == 1 and abi["runtimeVersion"] == 1 and abi["callConvention"] == "cdecl",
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
    check_halo(desc, args.platform, abi["statusCodes"])
    manifest = dict(abi, schema=1, platform=args.platform, buildId=args.build_id, abiDigest=abi_digest,
                    haloVersion=desc["version"], haloSignature=desc["signature"], haloDigest=halo_digest,
                    typeGuid=desc["types"][0]["guid"])
    files = {"include/nova/language.h": c_header(abi, manifest),
             "Nova.Language.g.cs": cs_source(abi, manifest),
             "manifest.json": json.dumps(manifest, indent=2) + "\n"}
    for name, text in files.items():
        path = args.out / name
        path.parent.mkdir(parents=True, exist_ok=True)
        if not path.is_file() or path.read_bytes() != text.encode("utf-8"):
            path.write_text(text, encoding="utf-8", newline="\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for field in ("abi", "description", "out"):
        parser.add_argument("--" + field, required=True, type=Path)
    for field in ("platform", "digest", "build-id"):
        parser.add_argument("--" + field, required=True)
    args = parser.parse_args()
    try:
        generate(args)
    except (ValueError, TypeError, KeyError, OSError, IndexError, AttributeError) as error:
        print(f"language generation failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
