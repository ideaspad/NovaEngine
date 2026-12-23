"""RmlUi 6.1 registry for a reviewed, immutable C++ embedded HUD only.

This is deliberately a small accepted language. Unrecognized inputs use the
upstream factory. No application data, script or build flag supplies the pin.
"""
import argparse
import ast
import hashlib
from pathlib import Path
import re
import xml.etree.ElementTree as ET


FACTORY_SHA256 = "58f3eb37ba01daf8d44efdc588997b7990424e2370547bbba69a4bfe3e972e34"
OPTIONAL = {"img", "handle"}
ATTRIBUTES = {
    "rml": set(), "head": set(), "title": set(), "link": {"type", "href"},
    "body": {"data-model"}, "div": {"id"}, "button": {"id", "data-event-click"},
    "img": {"id", "src"}, "handle": {"id"},
}


def closure_digest(files):
    """Bind filenames and contents, including host entry points and the script ABI."""
    result = hashlib.sha256()
    for path in sorted(files, key=lambda p: p.name):
        result.update(path.name.encode() + b"\0")
        result.update(hashlib.sha256(path.read_bytes().replace(b"\r\n", b"\n")).digest())
    return result.hexdigest()


def literal(source, name):
    # Only adjacent ASCII string literals with unambiguous C++ escapes.
    if not re.fullmatch(r"[a-zA-Z_]\w*", name):
        raise ValueError("invalid symbol")
    token = r'"(?:[^"\\\n]|\\(?:["\\n]|x[0-9a-fA-F]{2}(?![0-9a-fA-F])))*"'
    declarations = re.findall(r"^inline constexpr char " + name + r"\[\]\s*=\s*((?:" + token + r"\s*)+);$",
                              source, re.M)
    if len(declarations) != 1:
        raise ValueError("unknown or ambiguous embedded document")
    return b"".join(ast.literal_eval("b" + t) for t in re.findall(token, declarations[0])).decode()


def requirements(document, stylesheet, stylesheet_name, declared=()):
    """Union declared and observed element kinds. Unknown markup restores every instancer."""
    used = set(declared)
    if (not used <= OPTIONAL or "<!" in document or "<?" in document
            or not re.fullmatch(r"[\w-]+\.rcss", stylesheet_name)
            or re.search(r"[@\\]|url\s*\(|decorator|filter|font-effect|cursor|image|sprite", stylesheet, re.I)):
        raise ValueError("unknown or extensible RML profile")
    root = ET.fromstring(document)
    if root.tag != "rml" or [child.tag for child in root] != ["head", "body"]:
        raise ValueError("unexpected document structure")
    for element in root.iter():
        tag = element.tag
        if tag not in ATTRIBUTES or not set(element.attrib) <= ATTRIBUTES[tag]:
            raise ValueError("dynamic or unrecognized element or attribute")
        if tag == "link" and element.attrib != {"type": "text/rcss", "href": stylesheet_name}:
            raise ValueError("external stylesheet or template")
        if any("{" in value or "}" in value for value in element.attrib.values()):
            raise ValueError("dynamic attribute")
        for text in (element.text, element.tail):
            # Only simple escaped text bindings can prove a closed DOM.
            if re.search(r"[{}]", re.sub(r"\{\{\s*[A-Za-z_]\w*\s*\}\}", "", text or "")):
                raise ValueError("unknown interpolation")
        if tag in OPTIONAL:
            used.add(tag)
    return used


def without_form_bindings(source):
    """Remove only the three form-specific members from the pinned factory."""
    members = {"data_view_value": 2, "data_view_checked": 2, "data_controller_value": 3}
    pattern = re.compile(r"\b(?:" + "|".join(members) + r")\b")
    kept = []
    for line in source.splitlines(keepends=True):
        match = pattern.search(line)
        if match is None:
            kept.append(line)
        else:
            members[match[0]] -= 1
    if any(members.values()):
        raise ValueError("unexpected form binding registration")
    return "".join(kept)


def specialize(source, used):
    if hashlib.sha256(source.encode()).hexdigest() != FACTORY_SHA256:
        raise ValueError("unreviewed RmlUi factory")
    # The closed grammar excludes form controls, data-value and data-checked.
    # Text, button clicks, ordinary views and structural bindings stay registered.
    for marker in ("// Control elements", "// Control element instancers", "// XML node handlers for control elements"):
        start = source.index(marker)
        end = source.index("}" if marker.startswith("// XML") else "// Data binding views", start)
        source = source[:start] + source[end:]
    for name in sorted(OPTIONAL - used):
        lines = source.splitlines(keepends=True)
        matched = [line for line in lines if f"element_{name}" in line]
        if len(matched) != 2 or f'RegisterElementInstancer("{name}"' not in matched[1]:
            raise ValueError("unexpected element registration")
        source = "".join(line for line in lines if line not in matched)
    return without_form_bindings(source)


def main():
    parser = argparse.ArgumentParser()
    for name in ("source", "factory", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    for name in ("rml", "rcss", "stylesheet", "pin"):
        parser.add_argument("--" + name, required=True)
    parser.add_argument("--inputs", type=Path, nargs="+", required=True)
    parser.add_argument("--keep", nargs="*", default=[])
    args = parser.parse_args()
    try:
        if args.source not in args.inputs or closure_digest(args.inputs) != args.pin:
            raise ValueError("changed embedded app, build configuration or script ABI")
        app = args.source.read_text(encoding="utf-8")
        used = requirements(literal(app, args.rml), literal(app, args.rcss), args.stylesheet, args.keep)
        output = specialize(args.factory.read_text(encoding="utf-8"), used)
        args.output.parent.mkdir(exist_ok=True, parents=True)
        if not args.output.is_file() or args.output.read_bytes() != output.encode():
            args.output.write_bytes(output.encode())
    except (OSError, ValueError, SyntaxError, ET.ParseError) as exc:
        print(exc)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
