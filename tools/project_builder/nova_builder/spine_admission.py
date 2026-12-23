"""P03 admission shared by native builds, compiled Web packages and their readers."""
from __future__ import annotations

from pathlib import Path
import re

from .enhanced_profile import SPINE_LOCKED_RE


OFFICIAL_MODE = "OfficialSpineCpp42"
WEB_SPINE_LIBRARIES = (
    "libnova_spine_2d_bridge.a", "libnova_spine_bridge.a", "libnova_spine_vendor_42.a",
)


def official_spine_required(manifest: dict) -> bool:
    features = manifest.get("presentationFeatures", {})
    profile = manifest.get("presentationProfile", {})
    if not isinstance(features, dict) or not isinstance(profile, dict) or not isinstance(profile.get("spine", {}), dict):
        raise ValueError("Invalid Spine presentation metadata")
    spine = profile.get("spine", {})
    for row, key in ((spine, "required"), (spine, "officialVendorAdmitted"),
                     (features, "officialSpineVendorAdmitted")):
        if key in row and type(row[key]) is not bool:
            raise ValueError("Spine admission switches must be booleans")
    if not (spine.get("required") or spine.get("officialVendorAdmitted")
            or features.get("officialSpineVendorAdmitted")
            or OFFICIAL_MODE in (spine.get("runtimeMode"), features.get("spineRuntimeMode"))):
        return False
    if not (features.get("officialSpineVendorAdmitted") is True and features.get("spineEnabled") is True
            and spine.get("officialVendorAdmitted") is True and spine.get("enabled") is True
            and spine.get("runtimeMode") == features.get("spineRuntimeMode") == OFFICIAL_MODE
            and SPINE_LOCKED_RE.fullmatch(str(spine.get("runtimeVersion")))):
        raise ValueError("Required Spine needs signed official Spine 4.2 admission")
    licenses = manifest.get("thirdPartyLicenses")
    if not isinstance(licenses, list) or not any(
        isinstance(row, dict) and str(row.get("name", "")).lower().startswith("spine")
        and isinstance(row.get("license"), str)
        and row["license"].strip().upper() not in ("", "UNKNOWN", "MISSING")
        for row in licenses
    ):
        raise ValueError("Missing signed official Spine license declaration")
    return True


def admitted_checkout(vendor: Path | None, *, required: bool, inventory: Path | None = None) -> Path | None:
    # The lock reader also uses the manifest serializer.
    from .toolchain_lock import load_inventory, locked_spine_checkout, verify_spine_checkout

    if not required:
        if vendor is not None:
            raise ValueError("--spine-vendor-dir requires signed official Spine admission")
        return None
    if vendor is None:
        raise ValueError("Official Spine requires --spine-vendor-dir pointing to the admitted checkout")
    root = verify_spine_checkout(vendor)
    if inventory is not None and locked_spine_checkout(load_inventory(inventory)) != root:
        raise ValueError("Web spine-cpp path differs from verified inventory")
    return root


def check_spine_cache(build: Path, vendor: Path | None, *, target: str) -> None:
    """Check the actual configure result, including stale values after a profile change."""
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    enabled = re.findall(r"^NOVA_ENABLE_SPINE:[A-Z]+=(.*)$", cache, re.M)
    roots = re.findall(r"^NOVA_SPINE_VENDOR_DIR:[A-Z]+=(.*)$", cache, re.M)
    if enabled != ["ON" if vendor else "OFF"] or len(roots) != 1:
        raise ValueError(f"Configured {target} Spine switch or checkout differs from request")
    if vendor is None:
        if roots[0]:
            raise ValueError(f"Disabled {target} Spine retained a vendor checkout")
    elif not roots[0] or not Path(roots[0]).is_absolute() or Path(roots[0]).resolve(strict=True) != vendor:
        raise ValueError(f"Configured {target} Spine checkout differs from request")


def check_web_spine_cache(build: Path, vendor: Path | None) -> None:
    check_spine_cache(build, vendor, target="Web")


def spine_vendor_identity() -> dict[str, str]:
    from .toolchain_lock import SPINE_COMMIT, SPINE_CPP_SHA256, SPINE_LICENSE_SHA256

    return {
        "spineVendorCommit": SPINE_COMMIT,
        "spineCppSha256": SPINE_CPP_SHA256,
        "spineLicenseSha256": SPINE_LICENSE_SHA256,
    }


def web_spine_receipt(wasm_sha256: str) -> dict:
    return {
        **spine_vendor_identity(),
        "wasmSha256": wasm_sha256,
        "linkedLibraries": list(WEB_SPINE_LIBRARIES),
    }


def require_web_spine_catalog(catalog: dict | None) -> None:
    if (not isinstance(catalog, dict) or catalog.get("explicitEmpty") is not False
            or catalog.get("spineEnabled") is not True):
        raise ValueError("Official Web Spine requires an enabled nonempty catalog")


def check_web_spine_receipt(manifest: dict, artifacts: dict) -> None:
    """Require the signed build's binary, dependencies and source identity to agree."""
    delivery = manifest.get("delivery", {})
    if manifest.get("target") != "web" or not isinstance(delivery, dict):
        if "webSpineVendor" in manifest:
            raise ValueError("Web Spine receipt outside compiled Web delivery")
        return
    compiled = (delivery.get("compiled") is True or delivery.get("kind") == "web_wasm"
                or any(name.lower().endswith(".wasm") for name in artifacts))
    if not compiled or not official_spine_required(manifest):
        if "webSpineVendor" in manifest:
            raise ValueError("Unexpected Web Spine receipt for unofficial or template delivery")
        return
    require_web_spine_catalog(manifest.get("presentationCatalog"))
    signing = manifest.get("signing")
    if not isinstance(signing, dict) or signing.get("signed") is not True:
        raise ValueError("Official Web Spine requires a signed manifest")
    entry = delivery.get("entryPoint")
    if (delivery.get("compiled") is not True or delivery.get("kind") != "web_wasm"
            or not isinstance(entry, str) or not entry.lower().endswith(".wasm") or entry not in artifacts):
        raise ValueError("Official Web Spine requires a compiled WASM entry point")
    digest = artifacts[entry].get("sha256")
    if (not isinstance(digest, str) or not re.fullmatch(r"[0-9a-f]{64}", digest)
            or manifest.get("webSpineVendor") != web_spine_receipt(digest)):
        raise ValueError("Official Web Spine receipt differs from the admitted inputs or WASM artifact")
