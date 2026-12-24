"""Fixed cross-frontend acceptance catalog. No fallback on frontend failure."""
from .request import ROOT, Normalized, Request, ShaderError, normalize

BASE = "tools/shader_compiler/fixtures/"
FAMILIES = ("sprite", "sdf_text", "rmlui")


def validate_catalog(requests, *, root=ROOT) -> list[Normalized]:
    """Validate and normalize a catalog of Requests, rejecting empty lists, bad types, or duplicate variants."""
    if isinstance(requests, (str, bytes)) or not isinstance(requests, (list, tuple)):
        raise ShaderError("catalog", "catalog must be a list or tuple of Request entries")
    if not requests:
        raise ShaderError("catalog", "catalog must be non-empty")
    normalized: list[Normalized] = []
    seen: set[tuple[str, str]] = set()
    for idx, item in enumerate(requests):
        if not isinstance(item, Request):
            raise ShaderError("catalog", f"catalog[{idx}] must be a Request instance")
        norm = normalize(item, root=root)
        key = (norm.shader_id, norm.variant)
        if key in seen:
            raise ShaderError("duplicate", f"duplicate catalog variant {key!r}", norm.source)
        seen.add(key)
        normalized.append(norm)
    return normalized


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
