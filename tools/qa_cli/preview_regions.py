"""Read-only, single-frame RGBA8 comparison. A match grants no write access."""


def _validate(width, height, regions, allowed):
    if type(width) is not int or type(height) is not int or width <= 0 or height <= 0:
        raise ValueError("expected positive integer dimensions")
    if type(regions) is not dict or not regions:
        raise ValueError("expected named rectangles")
    previous = []
    for name, rect in regions.items():
        if type(name) is not str or not name.strip():
            raise ValueError("expected a nonempty region name")
        if type(rect) is not tuple or len(rect) != 4 or any(type(n) is not int for n in rect):
            raise ValueError("expected four integer rectangle edges")
        left, top, right, bottom = rect
        if not (0 <= left < right <= width and 0 <= top < bottom <= height):
            raise ValueError("empty or out-of-bounds rectangle")
        if any(left < r and l < right and top < b and t < bottom for l, t, r, b in previous):
            raise ValueError("overlapping rectangles")
        previous.append(rect)
    if (type(allowed) is not tuple or not allowed
            or not all(type(name) is str and name in regions for name in allowed)
            or len(set(allowed)) != len(allowed)):
        raise ValueError("expected unique, known region names")


def compare_rgba(before, after, *, width, height, regions, allowed):
    """Compare tightly packed bytes in row-major order, counting pixels once.

    Rectangles have half-open edges (left, top, right, bottom). Every allowed
    region must change. A difference elsewhere, even inside another named
    region, is outside the requested scope. No color tolerance is applied.
    """
    _validate(width, height, regions, allowed)
    stride = width * 4
    if any(type(image) is not bytes or len(image) != stride * height for image in (before, after)):
        raise ValueError("expected two complete, tightly packed RGBA8 byte buffers")

    counts = dict.fromkeys(regions, 0)
    changed = outside = 0
    first = None
    for y in range(height):
        start = y * stride
        a = before[start:start + stride]
        b = after[start:start + stride]
        if a == b:
            continue
        spans = [(name, left, right) for name, (left, top, right, bottom) in regions.items()
                 if top <= y < bottom]
        for pos in range(0, stride, 4):
            if a[pos:pos + 4] == b[pos:pos + 4]:
                continue
            changed += 1
            x = pos // 4
            region = next((name for name, left, right in spans if left <= x < right), None)
            if region is not None:
                counts[region] += 1
            if region not in allowed:
                outside += 1
                if first is None:
                    first = [x, y]
    missing = [name for name in allowed if not counts[name]]
    return dict(matches=not missing and outside == 0, changedPixels=changed, byRegion=counts,
                outsideChanges=outside, firstOutside=first, missing=missing)
