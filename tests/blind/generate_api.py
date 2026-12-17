"""Generate the local script contract from the isolated ClassDB exporter."""
import json
from pathlib import Path
import re


def signatures(schema):
    host, = schema["types"]
    if host["name"] != "HostState":
        raise ValueError("host type")
    # ClassDB's integer Variant transport maps to the bridge's int32.
    types = {"Int64": "int", "Nil": "void"}
    for method in host["methods"]:
        params = ["var host : HostState"]
        params += [f"{p['name']} : {types[p['type']]}" for p in method["parameters"]]
        yield f"{method['name']}({'; '.join(params)}) : {types[method['returnType']]}"


def verify_bindings(doc, bridge):
    """Read the registered externs and their actual C++ prototypes independently."""
    source = bridge.read_text()
    found = []
    for symbol, name in re.findall(r'addExtern<DAS_BIND_FUN\((\w+)\)>.*?"(\w+)"', source):
        ret, params = re.search(rf"(int32_t|void) {symbol}\(([^)]*)\)", source).groups()
        host, *args = params.split(", ")
        if host != "Invocation& frame":
            raise ValueError(symbol)
        args = ["var host : HostState"] + [re.fullmatch(r"int32_t (\w+)", p)[1] + " : int" for p in args]
        found.append(f"{name}({'; '.join(args)}) : {ret.replace('int32_t', 'int')}")
    if len(found) != 3 or sorted(found) != sorted(re.findall(r"^- `([^`]+)`$", doc, re.M)):
        raise ValueError("public bridge signature mismatch")


def generate(schema):
    fields = schema["types"][0]["properties"]
    exported = [f"{p['name']} (field {p['stableFieldId']}, int)" for p in fields if "Export" in p["flags"]]
    text = "# Local gameplay API\n\n" + "\n".join(f"- `{sig}`" for sig in sorted(signatures(schema)))
    text += "\n\nObserved fields available to scripts — " + ", ".join(exported)
    text += """

The score bundle accepts one exported hit rule in res://patch/game.das.
Use the gen2 form below, replacing the decimal multiplier with an integer
from 0 to 999. No unsafe code, globals, additional imports or macros.
The host also exposes owner_score for the scene attribute. This restricted
rule reads the script field instead. The optional res://patch/game.json
sets a unit delta using {"delta":1} with an integer from 0 to 100.

Use res://patch/hud.rml with this exact score binding and button.
<rml><body><span id="score">{{score}}</span><button id="hit">Hit</button></body></rml>
In res://patch/hud.rcss use #hit { left: 0px; } with a decimal offset.
The button is 8 by 6 pixels at y=8. The label is a score bar in the
offscreen preview. Submit a replacement rule at a fixed tick boundary.
"""
    for factor in (1, 2, 7):
        text += f"""
```das
options gen2
require nova_host
[export]
def hit(var host : HostState; delta : int) : int {{
    let score = read_field(host, 7) + delta * {factor}
    write_field(host, 7, score)
    return score
}}
```
"""
    return text


if __name__ == "__main__":
    import sys
    Path(sys.argv[2]).write_bytes(generate(json.loads(Path(sys.argv[1]).read_text())).encode())

