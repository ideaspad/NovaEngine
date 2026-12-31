"""Identify visible placement fields. A selection can only request a preview.

The project supplies the same locator and held display it uses for inspection.
The caller owns decline/blocked, independent approval and final verification.
"""

from copy import deepcopy
from hashlib import sha256

import inspect_impact as impact
import preview_override as preview
from nova_observe import integer, require


def _proposal(decision):
    require(type(decision) is dict and decision.keys() == {"action", "id", "value"}
            and decision["action"] == "propose" and type(decision["id"]) is str
            and decision["id"], "invalid placement proposal")
    value = decision["value"]
    require(preview._number(value), "invalid placement value")
    return decision["id"], value


def _items(live, proof, locate, pin):
    policy = deepcopy(live.policy)
    row, files, _ = preview._sample(live, proof, policy)
    require(live.pin == pin and integer(row["layout"], 1) and impact.same(row["draws"], row["instances"]),
            "stale or incomplete displayed bindings")
    reads = {name: sha256(value).hexdigest() for name, value in files.items()}
    scope = dict(session=row["session"], frame=row["frame"], generation=row["layout"],
                 digest=row["activeDigest"], receipt=row["receipt"], readback=row["readback"])
    items = []
    local = {}
    for draw in row["draws"]:
        if draw["view"] != "Scene":
            continue
        x, y, w, h = draw["rect"]
        require(integer(w, 1) and integer(h, 1), "invalid placement bounds")
        point = [x + w // 2, y + h // 2]
        if not all(integer(v, 0, limit - 1) for v, limit in zip(point, policy["size"])):
            continue
        chosen = locate(proof, row["frame"], *point, session=row["session"],
                        generation=row["layout"], digest=row["activeDigest"])
        require(impact.same(chosen["point"], point)
                and all(impact.same(chosen[k], value) for k, value in scope.items()),
                "mismatched placement observation")
        target = chosen["address"]
        if not target or chosen["writable"] is not True or chosen["reasons"]:
            continue
        require(target["instance"] == draw["instance"], "wrong displayed instance")
        reasons = set()
        instances = impact.check_instance_set(dict(instances=row["instances"], complete=True), chosen, reasons)
        impact.check_binding(target, chosen, instances, reasons)
        facts = impact.check_source(files, target, chosen, reads, reasons)
        if reasons:
            continue
        value = preview._source_number(facts)
        if value is None:
            continue
        item = dict(address={k: deepcopy(target[k]) for k in impact.ADDRESS}, point=point, current=value)
        item["id"] = preview._pin(dict(pin=pin, instance=target["instance"], **item))[:16]
        local[item["id"]] = facts["override"]["supplied"]
        items.append(item)
    require(len({i["id"] for i in items}) == len(items), "ambiguous placement id")
    require(pin == preview._pin(proof), "changed placement observation")
    return sorted(items, key=lambda i: i["id"]), policy, local


class PlacementMenu:
    """Freeze a single verified observation, independent of the approved target."""

    def __init__(self, live, proof, *, locate):
        try:
            self._live = live
            self._locate = locate
            self._proof = deepcopy(proof)
            self._pin = live.pin
            self._items, policy, _ = _items(live, self._proof, locate, self._pin)
            self._policy_pin = preview._pin(policy)
        except (LookupError, TypeError, ArithmeticError, AttributeError, OSError) as exc:
            raise ValueError("incomplete placement evidence") from exc

    @property
    def items(self):
        return deepcopy(self._items)

    def prepare(self, decision):
        token, value = _proposal(decision)
        item = next((i for i in self._items if i["id"] == token), None)
        require(item is not None, "unknown placement in this observation")
        try:
            current, policy, local = _items(self._live, self._proof, self._locate, self._pin)
            require(preview._pin(policy) == self._policy_pin and impact.same(current, self._items),
                    "changed placement evidence")
            expected = policy["expected"]
            require(impact.same(item["address"], policy["target"]) and impact.same(item["point"], policy["point"])
                    and impact.same(value, policy["write"]) and expected["overrideExists"] is local[token]
                    and policy.get("replaceLocal", False) is local[token]
                    and preview._number(expected["effective"]) and item["current"] == expected["effective"],
                    "outside approved intent")
            request = preview.prepare_request(self._live, self._proof, point=item["point"],
                                              address=item["address"], value=value)
            require(request["base"]["policyPin"] == self._policy_pin and request["base"]["livePin"] == self._pin,
                    "changed preview scope")
            return request
        except (LookupError, TypeError, ArithmeticError, AttributeError, OSError) as exc:
            raise ValueError("incomplete placement evidence") from exc
