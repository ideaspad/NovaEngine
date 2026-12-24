"""Canonical request and conservative local include closure."""
from dataclasses import dataclass
from hashlib import sha256
import json
import math
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[3]
STAGES = {"vertex": "vert", "fragment": "frag", "compute": "comp"}
PROFILES = ("spirv13", "glsl_es300")
NAME = r"[A-Za-z_][A-Za-z0-9_]*"
VOLATILE = re.compile(r"\b__(?:FILE|DATE|TIME|TIMESTAMP)__\b")


def digest(data):
    return sha256(data).hexdigest()


def canonical(value):
    return (json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"), allow_nan=False)
            + "\n").encode("utf-8")


def canonical_v2(value):
    """Canonical JSON bytes C(x) per docs/architecture/SHADER_PACKAGE.md §1 (no BOM, no trailing LF)."""
    return json.dumps(value, sort_keys=True, separators=(",", ":"), ensure_ascii=True, allow_nan=False).encode("utf-8")


def hash_v2(value):
    """SHA-256 hex digest H(x) = sha256(C(x)) per docs/architecture/SHADER_PACKAGE.md §1."""
    return sha256(canonical_v2(value)).hexdigest()


HEX64_LOWER = re.compile(r"^[0-9a-f]{64}$")
ZERO_HEX64 = "0" * 64


def validate_utf8_name(value, field, *, allow_empty=False, error_code="shader_schema"):
    """Validate UTF-8 string with no control chars or lone surrogates (SHADER_PACKAGE.md §1)."""
    if not isinstance(value, str):
        raise ShaderError(error_code, f"{field} must be a string")
    if not allow_empty and not value:
        raise ShaderError(error_code, f"{field} must be non-empty")
    for ch in value:
        code = ord(ch)
        if code < 0x20 or code == 0x7F or 0xD800 <= code <= 0xDFFF:
            raise ShaderError(error_code, f"{field} contains forbidden control or surrogate character")
    return value


def validate_rel_path(value, field, *, error_code="shader_artifact"):
    """Validate package/project relative path per SHADER_PACKAGE.md §1."""
    validate_utf8_name(value, field, allow_empty=False, error_code=error_code)
    if value.startswith("/") or value.endswith("/") or "\\" in value or ":" in value or "%" in value:
        raise ShaderError(error_code, f"invalid relative path {value!r} in {field}")
    segments = value.split("/")
    for seg in segments:
        if not seg or seg in (".", ".."):
            raise ShaderError(error_code, f"invalid path segment in {field}: {value!r}")
    return value


def validate_hex64(value, field, *, error_code="shader_schema"):
    """Validate non-zero 64-character lowercase hex SHA-256 string (SHADER_PACKAGE.md §1)."""
    if not isinstance(value, str) or not HEX64_LOWER.fullmatch(value) or value == ZERO_HEX64:
        raise ShaderError(error_code, f"{field} must be a non-zero 64-char lowercase hex SHA-256 string")
    return value


def validate_u32(value, field, *, error_code="shader_schema"):
    """Validate unsigned 32-bit integer (rejecting booleans and floats)."""
    if type(value) is not int or value < 0 or value > 0xFFFFFFFF:
        raise ShaderError(error_code, f"{field} must be an unsigned 32-bit integer")
    return value


MAX_JSON_DEPTH = 64
MAX_INCLUDE_DEPTH = 64
MAX_INCLUDE_FILES = 256


def _check_json_depth(value, depth, error_code):
    stack = [(value, depth)]
    while stack:
        cur, d = stack.pop()
        if d > MAX_JSON_DEPTH:
            raise ShaderError(error_code, f"JSON nesting depth exceeds limit {MAX_JSON_DEPTH}")
        if isinstance(cur, dict):
            for v in cur.values():
                if isinstance(v, (dict, list)):
                    stack.append((v, d + 1))
        elif isinstance(cur, list):
            for v in cur:
                if isinstance(v, (dict, list)):
                    stack.append((v, d + 1))


def parse_strict_json(raw_bytes, *, require_canonical=False, error_code="shader_schema"):
    """Parse UTF-8 JSON rejecting BOM, duplicate keys, NaN/Inf, excessive nesting, and optionally non-canonical bytes."""
    if not isinstance(raw_bytes, (bytes, bytearray)):
        raise ShaderError(error_code, "expected raw JSON bytes")
    data = bytes(raw_bytes)
    if data.startswith(b"\xef\xbb\xbf"):
        raise ShaderError(error_code, "UTF-8 BOM is forbidden")
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise ShaderError(error_code, f"invalid UTF-8 JSON: {exc}") from exc

    # Fast pre-scan for excessive bracket nesting to avoid Python C-stack RecursionError.
    depth = 0
    in_str = False
    esc = False
    for ch in text:
        if in_str:
            if esc:
                esc = False
            elif ch == "\\":
                esc = True
            elif ch == '"':
                in_str = False
        else:
            if ch == '"':
                in_str = True
            elif ch in "{[":
                depth += 1
                if depth > MAX_JSON_DEPTH:
                    raise ShaderError(error_code, f"JSON nesting depth exceeds limit {MAX_JSON_DEPTH}")
            elif ch in "}]":
                depth = max(0, depth - 1)

    def _no_duplicate_keys(pairs):
        obj = {}
        for k, v in pairs:
            if k in obj:
                raise ShaderError(error_code, f"duplicate JSON key {k!r}")
            obj[k] = v
        return obj

    def _reject_constant(token):
        raise ShaderError(error_code, f"forbidden JSON constant {token!r}")

    def _parse_float(token):
        value = float(token)
        if not math.isfinite(value):
            _reject_constant(token)
        return value

    try:
        parsed = json.loads(text, object_pairs_hook=_no_duplicate_keys, parse_constant=_reject_constant,
                            parse_float=_parse_float)
    except ShaderError:
        raise
    except (json.JSONDecodeError, ValueError, RecursionError) as exc:
        raise ShaderError(error_code, f"malformed JSON: {exc}") from exc

    _check_json_depth(parsed, 0, error_code)
    if require_canonical and canonical_v2(parsed) != data:
        raise ShaderError(error_code, "JSON bytes are not in canonical C(x) form")
    return parsed


class ShaderError(ValueError):
    def __init__(self, code, message, source="<request>", line=1, column=1):
        self.code, self.source, self.line, self.column = code, str(source), line, column
        super().__init__(f"{source}:{line}:{column}: [{code}] {message}")


def relative(root, name):
    if not isinstance(name, (str, Path)):
        raise ShaderError("path", "source path must be a string or Path", name)
    raw = str(name)
    if not raw or any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in raw):
        raise ShaderError("path", "source path is empty or contains forbidden control characters", name)
    root_resolved = Path(root).resolve()
    try:
        candidate = (root_resolved / raw.replace("\\", "/")).resolve()
    except (OSError, ValueError) as exc:
        raise ShaderError("path", f"invalid source path: {exc}", name) from exc
    if not candidate.is_relative_to(root_resolved):
        raise ShaderError("path", "source escapes repository", name)
    if candidate == root_resolved:
        raise ShaderError("path", "source must name a file within repository", name)
    return candidate.relative_to(root_resolved).as_posix()


def clean(text):
    # Preserve token coordinates. Do not interpret commented includes or strings as directives.
    def mask(match):
        token = match[0]
        return re.sub(r"[^\n]", " ", token) if token.startswith("/") else token
    return re.sub(r'"(?:\\.|[^"\\])*"|//[^\n]*|/\*.*?\*/', mask, text, flags=re.S)


def closure(root, main):
    files = {}
    stack = []

    def visit(name, origin, line, column):
        if name in stack:
            raise ShaderError("cycle", " -> ".join(stack + [name]), origin, line, column)
        if name in files:
            return
        if len(stack) >= MAX_INCLUDE_DEPTH:
            raise ShaderError("include", f"include nesting depth exceeds limit {MAX_INCLUDE_DEPTH}", origin, line, column)
        if len(files) >= MAX_INCLUDE_FILES:
            raise ShaderError("include", f"include file count exceeds limit {MAX_INCLUDE_FILES}", origin, line, column)
        path = root / name
        try:
            data = path.read_bytes()
            text = clean(data.decode("utf-8-sig"))
        except (OSError, UnicodeError) as exc:
            raise ShaderError("include", f"missing or unreadable {name}", origin, line, column) from exc
        files[name] = data
        stack.append(name)
        for number, row in enumerate(text.splitlines(), 1):
            volatile = VOLATILE.search(row)
            if volatile:
                raise ShaderError("volatile", "non-deterministic builtin", name, number, volatile.start() + 1)
            directive = re.match(r"^\s*#\s*include\b\s*(.*)$", row)
            if directive:
                include = re.fullmatch(r'"([^"]+)"\s*', directive[1])
                start = directive.start(1) + 1
                if (not include or include[1].startswith(("/", "\\")) or "\\" in include[1]
                        or any(ord(c) < 0x20 or ord(c) == 0x7F for c in include[1])
                        or Path(include[1]).is_absolute() or ":" in include[1]):
                    raise ShaderError("include", "expected a quoted relative include", name, number, start)
                child = relative(root, Path(name).parent / include[1])
                visit(child, name, number, start)
            elif re.match(r"^\s*(?:#\s*(?:include_next|import)\b|(?:public\s+)?import\s+)", row):
                raise ShaderError("include", "only local #include is supported", name, number)
        stack.pop()

    visit(main, main, 1, 1)
    return dict(sorted(files.items()))


@dataclass(frozen=True)
class Request:
    shader_id: str
    source: str
    entry: str
    stage: str
    defines: tuple[str, ...] = ()
    profiles: tuple[str, ...] = PROFILES
    surface: str = "direct"


@dataclass(frozen=True)
class Normalized:
    shader_id: str
    variant: str
    spec: dict
    files: dict

    @property
    def source(self):
        return self.spec["source"]

    @property
    def stage(self):
        return self.spec["stage"]


def normalize(request, root=ROOT):
    root = Path(root).resolve()
    source = relative(root, request.source)
    if source.startswith("-"):
        raise ShaderError("path", "source path must not start with '-'", source)
    files = closure(root, source)
    if (not isinstance(request.shader_id, str)
            or not re.fullmatch(r"[A-Za-z0-9_./-]+", request.shader_id)
            or ".." in request.shader_id
            or request.shader_id.startswith("/")
            or request.shader_id.endswith("/")
            or any(seg in ("", ".", "..") for seg in request.shader_id.split("/"))):
        raise ShaderError("id", "invalid shaderId", source)
    if not isinstance(request.entry, str) or not re.fullmatch(NAME, request.entry):
        raise ShaderError("entry", "expected a nonempty entry identifier", source)
    # Anchor request errors at the entry declaration if present, otherwise at the TU start.
    site = (source, 1, 1)
    for name in (source, *files):
        text = clean(files[name].decode("utf-8-sig"))
        found = re.search(rf"\b{request.entry}\s*\(", text)
        if found:
            site = (name, text.count("\n", 0, found.start()) + 1, found.start() - text.rfind("\n", 0, found.start()))
            break
    if not isinstance(request.stage, str) or request.stage not in STAGES:
        raise ShaderError("stage", f"unknown stage {request.stage!r}", *site)
    suffix = Path(source).suffix.lower()
    if suffix not in (".slang", ".glsl", ".vert", ".frag", ".comp"):
        raise ShaderError("frontend", f"unsupported source extension {suffix}", source)
    frontend = "slang" if suffix == ".slang" else "glsl450"
    if frontend == "glsl450":
        if request.entry != "main":
            raise ShaderError("entry", "GLSL 450 requires main", *site)
        if suffix != ".glsl" and suffix != "." + STAGES[request.stage]:
            raise ShaderError("stage", "stage disagrees with GLSL suffix", *site)
        if not re.match(r"\s*#\s*version\s+450\b", clean(files[source].decode("utf-8-sig"))):
            raise ShaderError("frontend", "expected #version 450", source)
    if isinstance(request.defines, (str, bytes)):
        raise ShaderError("define", "defines must be a sequence of definition strings", source)
    try:
        raw_defines = list(request.defines)
    except TypeError as exc:
        raise ShaderError("define", "defines must be a sequence of definition strings", source) from exc
    macros = {}
    for define in raw_defines:
        if not isinstance(define, str):
            raise ShaderError("define", f"invalid definition {define!r}", source)
        key, sep, value = define.partition("=")
        value = value if sep else "1"
        if VOLATILE.search(define):
            raise ShaderError("volatile", "non-deterministic definition", source)
        if not re.fullmatch(NAME, key) or not re.fullmatch(r"[A-Za-z0-9_.+-]*", value) or key in macros:
            raise ShaderError("define", f"invalid or duplicate definition {define!r}", source)
        macros[key] = value
    if isinstance(request.profiles, (str, bytes)):
        raise ShaderError("profile", "profiles must be a sequence of target profile names", source)
    try:
        raw_profiles = list(request.profiles)
    except TypeError as exc:
        raise ShaderError("profile", "profiles must be a sequence of target profile names", source) from exc
    if any(not isinstance(p, str) for p in raw_profiles):
        raise ShaderError("profile", "profile names must be strings", source)
    profiles = set(raw_profiles)
    if not profiles or profiles.difference(PROFILES) or not isinstance(request.surface, str) or request.surface not in ("direct", "fbo"):
        raise ShaderError("profile", "unknown or empty target selection", source)
    profiles.add("spirv13")
    options = dict(entry=request.entry, stage=request.stage, frontend=frontend, profiles=sorted(profiles),
                   defines=dict(sorted(macros.items())), surface=request.surface)
    variant = digest(canonical(options))
    spec = dict(options, shaderId=request.shader_id, source=source, depDigests={k: digest(v) for k, v in files.items()})
    return Normalized(request.shader_id, variant, spec, files)
