"""Fixed cross-frontend acceptance catalog. No fallback on frontend failure."""
from .request import Request

BASE = "tools/shader_compiler/fixtures/"
FAMILIES = ("sprite", "sdf_text", "rmlui")


def catalog():
    items = []
    for name in FAMILIES:
        items.extend([
            Request(name, BASE + name + ".slang", "vertexMain", "vertex"),
            Request(name, BASE + name + ".slang", "fragmentMain", "fragment"),
            Request(name, BASE + "reference.vert", "main", "vertex"),
            Request(name, BASE + name + ".frag", "main", "fragment"),
        ])
    return items + [
        Request("sprite", BASE + "sprite.slang", "fragmentMain", "fragment", ("BRIGHT=2",)),
        Request("sprite", BASE + "sprite.slang", "vertexMain", "vertex", surface="fbo"),
        Request("pairs", BASE + "pairs.frag", "main", "fragment"),
        Request("compute", BASE + "compute.slang", "computeMain", "compute", profiles=("spirv13",)),
        Request("push", BASE + "push.frag", "main", "fragment", profiles=("spirv13",)),
    ]
