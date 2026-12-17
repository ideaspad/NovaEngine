"""Canonical request and conservative local include closure."""
from dataclasses import dataclass
from hashlib import sha256
import json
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


class ShaderError(ValueError):
    def __init__(self, code, message, source="<request>", line=1, column=1):
        self.code, self.source, self.line, self.column = code, str(source), line, column
        super().__init__(f"{source}:{line}:{column}: [{code}] {message}")


def relative(root, name):
    candidate = (root / str(name).replace("\\", "/")).resolve()
    if not candidate.is_relative_to(root):
        raise ShaderError("path", "source escapes repository", name)
    return candidate.relative_to(root).as_posix()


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
                if not include or Path(include[1]).is_absolute() or ":" in include[1]:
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
    files = closure(root, source)
    if not re.fullmatch(r"[A-Za-z0-9_./-]+", request.shader_id) or ".." in request.shader_id or request.shader_id.startswith("/"):
        raise ShaderError("id", "invalid shaderId", source)
    if not re.fullmatch(NAME, request.entry or ""):
        raise ShaderError("entry", "expected a nonempty entry identifier", source)
    # Anchor request errors at the entry declaration if present, otherwise at the TU start.
    site = (source, 1, 1)
    for name in (source, *files):
        text = clean(files[name].decode("utf-8-sig"))
        found = re.search(rf"\b{request.entry}\s*\(", text)
        if found:
            site = (name, text.count("\n", 0, found.start()) + 1, found.start() - text.rfind("\n", 0, found.start()))
            break
    if request.stage not in STAGES:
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
    macros = {}
    for define in request.defines:
        key, sep, value = define.partition("=")
        value = value if sep else "1"
        if VOLATILE.search(define):
            raise ShaderError("volatile", "non-deterministic definition", source)
        if not re.fullmatch(NAME, key) or not re.fullmatch(r"[A-Za-z0-9_.+-]+", value) or key in macros:
            raise ShaderError("define", f"invalid or duplicate definition {define!r}", source)
        macros[key] = value
    profiles = set(request.profiles)
    if not profiles or profiles.difference(PROFILES) or request.surface not in ("direct", "fbo"):
        raise ShaderError("profile", "unknown or empty target selection", source)
    profiles.add("spirv13")
    options = dict(entry=request.entry, stage=request.stage, frontend=frontend, profiles=sorted(profiles),
                   defines=dict(sorted(macros.items())), surface=request.surface)
    variant = digest(canonical(options))
    spec = dict(options, shaderId=request.shader_id, source=source, depDigests={k: digest(v) for k, v in files.items()})
    return Normalized(request.shader_id, variant, spec, files)
