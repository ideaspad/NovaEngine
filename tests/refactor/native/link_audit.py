"""RFCORE-01. Inspect the final Ninja link command, MSVC MAP and dumpbin /imports."""

from collections.abc import Iterable, Iterator
import re
import shlex


_SCOPES = r"(?:language|script(?:ing)?|dascript|vm|managed|coreclr|mono|ui|ui_presentation|vfx|trace|dev_session)"
_MODULE = re.compile(
    rf"(?:lib)?(?:nova[_.-]?)?(?:world|scene|{_SCOPES}|das|monosgen|clr|clrjit|mscoree|mscoreei|"
    r"hostfxr|hostpolicy|nethost|mscorlib|system\.private\.corelib|rmlui(?:core|debugger)?)"
    r"(?:[_.-].+)?", re.I)
_INPUT = re.compile(r"\.(?:lib|obj|dll|a|o)$", re.I)

# A World value in a graphics signature (e.g. DrawRecord) does not own a
# Store. Match World functions and Store specifically, including MSVC's U/V
# type prefixes, constructors and namespace backreferences in parameters.
# Double '?' starts a special name, e.g. ??8Version is value equality.
_SYMBOLS = (
    re.compile(r"\bworld::(?:Store|WorldService|SubmitDraws|OpenWorld|CloseWorld|QueryWorld)\b|"
               r"(?<!\?)\?\w+@world@nova@@|(?:\b|[UV]|\?\?[01])Store@world@(?:nova@|\d|@)"),
    re.compile(rf"\bnova::{_SCOPES}::|@{_SCOPES}@nova@@|\b(?:Rml|das)::|@(?:Rml|das)@@", re.I),
    # Require a whole symbol token. A folder such as coreclr_samples in the
    # dumpbin banner does not import the runtime.
    re.compile(r"(?<!\S)(?:__imp_)?_?(?:(?:hostfxr|coreclr|mono|nethost)_\w+|get_hostfxr_path|"
               r"CLRCreateInstance|CorBindToRuntime\w*|CorExeMain|CorDllMain|NovaLangBind|"
               r"nova_(?:world|ui|vm|vfx)_\w+)(?=\s|@|$)", re.I),
)


def _link_inputs(command: str) -> Iterator[str]:
    # Ninja wraps CMake's vs_link_exe in cmd /C "cd . && ... && cd .".
    wrapper = re.search(r'\s/c\s+"(.*)"\s*$', command, re.I)
    args = shlex.shlex((wrapper[1] if wrapper else command).replace("\\", "/"), posix=True)
    args.whitespace_split = True
    args.commenters = ""
    args.quotes = '"'
    for arg in args:
        if arg.startswith("@"):
            raise ValueError(f"unexpanded response file {arg}")
        option, colon, value = arg.partition(":")
        if colon and option.startswith(("/", "-")):
            # /IMPLIB and /OUT are outputs. /NODEFAULTLIB excludes an input.
            switch = option[1:].lower()
            if switch in ("wholearchive", "defaultlib", "delayload"):
                yield value.rsplit("/", 1)[-1]
            elif switch == "include" and any(pattern.search(value) for pattern in _SYMBOLS):
                raise ValueError(f"forbidden symbol {value}")
        elif _INPUT.search(arg):
            yield arg.rsplit("/", 1)[-1]


def _map_inputs(link_map: str) -> Iterator[str]:
    # MSVC prints the last column as archive:unit.cpp.obj, omitting .lib.
    # Also accept standalone objects and archive.lib(unit.obj).
    for row in link_map.splitlines():
        if not row.strip():
            continue
        member = row.rsplit(None, 1)[-1].rstrip(")")
        if _INPUT.search(member):
            for part in re.split(r"[:(]", member.replace("\\", "/")):
                yield part.rsplit("/", 1)[-1]


def audit(command: str, link_map: str, imports: str) -> list[str]:
    """Return diagnostics, or [] when all three inputs are present and clean."""
    errors = []

    def check(source: str, names: Iterable[str]) -> None:
        seen = set()
        for name in names:
            if name.lower() in seen:
                continue
            seen.add(name.lower())
            if _MODULE.fullmatch(_INPUT.sub("", name)):
                errors.append(f"{source}: forbidden input {name}")
        if not seen:
            errors.append(f"{source}: no recognizable inputs")

    try:
        check("command", _link_inputs(command))
    except ValueError as exc:
        errors.append(f"command: {exc}")
    check("map", _map_inputs(link_map))
    check("imports", re.findall(r"^[ \t]*(?:[^\r\n]*[/\\])?([\w.-]+\.dll)[ \t]*\r?$", imports, re.M | re.I))
    for source, text in (("map", link_map), ("imports", imports)):
        for pattern in _SYMBOLS:
            if hit := pattern.search(text):
                errors.append(f"{source}: forbidden symbol {hit[0]}")
    return errors
