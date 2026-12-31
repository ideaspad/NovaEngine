"""Verify the local CODE definitions of two Web variants without treating them as exports.

This adapter is loaded only on explicit package replay. The release aggregator
keeps its standalone manifest checks when no packages are supplied.
"""
from pathlib import Path

import prepare_release_targets as prepare


def capture(root: Path, matrix_path: Path, matrix_pin: str, proof_path: Path, proof_pin: str) -> dict:
    """Use only caller-provided roots. Rebuild the full reports, including delivery and isolation."""
    archives = matrix_path.parent / "packages"
    for directory in (root, matrix_path.parent, archives):
        prepare.builder._plain(directory)
    matrix = prepare.pinned(matrix_path, matrix_pin)
    prepare.require(matrix["schema"] == "nova.platform.matrix.v1", "expected a desktop matrix")
    sources = [(root / f"shipping-{name}", matrix["builds"][f"web/shipping/{name}"]["receipt"])
               for name in prepare.LANGUAGES]
    proof = prepare.web_link.capture(*sources)
    prepare.web_link.replay(proof, proof_path, proof_pin)
    verified = {}
    for name in prepare.LANGUAGES:
        key = f"web/shipping/{name}"
        prepare.verify_zip(archives, key, matrix["archives"][key], matrix["builds"][key])
        verified[name] = prepare.prepare_one(root, matrix, matrix_pin, key, None, proof, proof_pin)
    return verified


def match(report: dict, verified: dict) -> set[str]:
    """Match static reports only. Keep execution and review as independent blockers."""
    name = report.get("language")
    if name not in prepare.LANGUAGES or name not in verified:
        raise ValueError("unexpected Web shipping language")
    expected = verified[name]
    for section, original in expected.items():
        value = report.get(section)
        if section == "leakageCheck" and isinstance(value, dict):
            # The original scanner's absolute path is diagnostic. Accept
            # relocation, never accept different results or missing metadata.
            saved = value.get("shippingIsolationReport")
            if isinstance(saved, dict) and isinstance(saved.get("path"), str) and saved["path"]:
                value = {**value, "shippingIsolationReport": {
                    **saved, "path": original["shippingIsolationReport"]["path"]}}
        if prepare.builder._canonical(value) != prepare.builder._canonical(original):
            raise ValueError(f"Web {name} {section} does not match the pinned packages")
    return set(expected["sourceEvidence"]["webLinkEvidence"]["linkMap"]["symbols"])
