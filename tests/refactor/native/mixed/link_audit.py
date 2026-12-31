"""RFCORE-02. Check a single Graphics implementation in a mixed World consumer."""

from collections import Counter, defaultdict
import importlib.util
from pathlib import Path
import re


# Share the Ninja/MSVC input grammar with the direct consumer. The two audit
# policies differ: this consumer needs World and must exclude Direct.
_SPEC = importlib.util.spec_from_file_location("direct_link", Path(__file__).resolve().parents[1] / "link_audit.py")
_MSVC = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(_MSVC)

_NOVA = ("nova_graphics", "nova_world_resources", "nova_world", "nova_resources", "nova_runtime")
_SYSTEM = ("d3d12", "dxgi")
_FAULT = re.compile(r"\?(?:DrawObserved|RemoveLocal(?:(?:Test)?Device)?|RejectUpload|QuarantineForStop)@|"
                    r"@test@graphics@nova@@|nova::graphics::(?:test::|DrawObserved\b)")
_DIRECT = re.compile(r"@direct@nova@@|\bnova::direct::")
_ADDRESS = re.compile(r"[0-9A-Fa-f]{4}:[0-9A-Fa-f]{8,16}")
_GRAPHICS = re.compile(r"\?(\w+)@(?:(test|detail)@)?graphics@nova@@")
_MEMBER = re.compile(r"([\w.-]+?)(?:\.lib)?[:(][^:()]+\.obj\)?", re.I)


def _check_names(source, names, profile, errors):
    for name in sorted(set(names)):
        stem = _MSVC._INPUT.sub("", name.lower())
        if re.match(r"(?:lib)?(?:nova[_.-]?)?world(?:[_.-]|$)", stem) or stem == "scene.cpp":
            continue
        if profile == "fault" and re.match(r"(?:lib)?(?:nova[_.-]?)?trace(?:[_.-]|$)", stem):
            continue
        if (_MSVC._MODULE.fullmatch(stem) or re.match(r"(?:lib)?nova_direct(?:[_.-]|$)", stem)
                or (profile == "ship" and stem.startswith(("nova_graphics_test", "nova_graphics_trace")))):
            errors.append(f"{source}: forbidden input {name}")


def _check_symbols(source, text, profile, errors):
    rules = _MSVC._SYMBOLS + ((_DIRECT, _FAULT) if profile == "ship" else (_DIRECT,))
    for pattern in rules:
        for match in pattern.finditer(text):
            name = match[0]
            if "@world@" in name or name.startswith("world::") or "nova_world_" in name.lower():
                continue
            if profile == "fault" and name.lower() in ("@trace@nova@@", "nova::trace::"):
                continue
            errors.append(f"{source}: forbidden symbol {name}")
            break


def _check_implementations(link_map, profile, errors):
    archives = set()
    api = set()
    definitions = defaultdict(set)
    for line in link_map.splitlines():
        # Only MSVC function entries count. A $chain$ or $unwind$ record
        # references an address but is not an implementation of the function.
        fields = line.split()
        if len(fields) < 5 or not _ADDRESS.fullmatch(fields[0]) or fields[3] != "f":
            continue
        member = fields[-1].lower().replace("\\", "/").rsplit("/", 1)[-1]
        origin = _MEMBER.fullmatch(member)
        archive = origin[1] if origin else None
        if archive:
            archives.add(archive)
        symbol = fields[1]
        name = _GRAPHICS.match(symbol)
        if name:
            # First has overloads. Compare full decorated names so different
            # signatures and linker folding of distinct functions stay valid.
            definitions[symbol].add((fields[2].lower(), member))
            if name[2] == "detail":
                continue
            if archive != "nova_graphics":
                errors.append(f"map: {name[0]} provided by {member}, expected nova_graphics")
            else:
                api.add((name[1], name[2] == "test"))
    for archive in _NOVA:
        if archive not in archives:
            errors.append(f"map: no functions from {archive}")
    for symbol, providers in definitions.items():
        if len(providers) > 1:
            errors.append(f"map: duplicate graphics implementation {symbol}")
    needed = (("Draw", False),) if profile == "ship" else (("DrawObserved", False), ("RemoveLocal", True))
    for function, test in needed:
        if (function, test) not in api:
            errors.append(f"map: missing {function} from nova_graphics")


def audit(command: str, link_map: str, imports: str, profile: str) -> list[str]:
    """Inspect the final expanded link command, /MAP and dumpbin /imports."""
    if profile not in ("ship", "fault"):
        return [f"unknown graphics profile {profile!r}"]
    errors = []
    try:
        inputs = list(_MSVC._link_inputs(command))
    except ValueError as exc:
        return [f"command: {exc}"]
    counts = Counter(name.lower().removesuffix(".lib") for name in inputs)
    for name in (*_NOVA, *_SYSTEM):
        if not counts[name]:
            errors.append(f"command: missing {name}.lib")
        elif name in _NOVA and counts[name] > 1:
            errors.append(f"command: duplicate {name}.lib ({counts[name]} inputs)")
    _check_names("command", inputs, profile, errors)
    _check_names("map", _MSVC._map_inputs(link_map), profile, errors)
    _check_implementations(link_map, profile, errors)
    dlls = re.findall(r"^[ \t]*(?:[^\r\n]*[/\\])?([\w.-]+\.dll)[ \t]*\r?$", imports.lower(), re.M)
    for name in _SYSTEM:
        if name + ".dll" not in dlls:
            errors.append(f"imports: missing {name}.dll")
    _check_names("imports", dlls, profile, errors)
    _check_symbols("map", link_map, profile, errors)
    _check_symbols("imports", imports, profile, errors)
    return errors
