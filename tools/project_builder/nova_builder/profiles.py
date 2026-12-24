"""PKG-01: FeatureProfile & PlatformPolicy explicit dependency DAG and conflict resolver."""
from __future__ import annotations

from copy import deepcopy
from dataclasses import dataclass
import re
from typing import Any

MIN_WORKER_THREADS = 0
MAX_WORKER_THREADS = 8
DEFAULT_WORKER_THREADS = "auto"
DEFAULT_UI_THEME = "nova-dark"
_UI_THEME_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$")


class ResolveError(Exception):
    """Raised when FeatureProfile x PlatformPolicy x project dependency closure fails."""

    def __init__(self, code: str, message: str, details: dict[str, Any] | None = None):
        super().__init__(message)
        self.code = code
        self.message = message
        self.details = details or {}


@dataclass(frozen=True)
class ModuleSpec:
    name: str
    required: tuple[str, ...] = ()
    optional: tuple[str, ...] = ()
    conflicts: tuple[str, ...] = ()
    dev_only: bool = False
    is_graphics: bool = False


# Explicit module dependency DAG (docs/packaging.md §2 & §2.1)
MODULE_DAG: dict[str, ModuleSpec] = {
    "foundation": ModuleSpec("foundation"),
    "kernel": ModuleSpec("kernel", required=("foundation",)),
    "scene": ModuleSpec("scene", required=("kernel",)),
    "asset_runtime": ModuleSpec("asset_runtime", required=("kernel",)),
    "packaging_runtime": ModuleSpec("packaging_runtime", required=("foundation",)),
    "rhi_gles3": ModuleSpec("rhi_gles3", required=("kernel",), is_graphics=True),
    "rhi_d3d12": ModuleSpec("rhi_d3d12", required=("kernel",), is_graphics=True),
    "rhi_vulkan": ModuleSpec("rhi_vulkan", required=("kernel",), is_graphics=True),
    "rhi_metal": ModuleSpec("rhi_metal", required=("kernel",), is_graphics=True),
    "rhi_webgl2": ModuleSpec("rhi_webgl2", required=("kernel",), is_graphics=True),
    "graphics_2d": ModuleSpec("graphics_2d", required=("scene",), is_graphics=True),
    "vfx_2d_cpu": ModuleSpec("vfx_2d_cpu", required=("graphics_2d",), is_graphics=True),
    "ui_rmlui": ModuleSpec("ui_rmlui", required=("graphics_2d",), is_graphics=True),
    "ui_rmlui_nofreetype": ModuleSpec("ui_rmlui_nofreetype", required=("graphics_2d",), conflicts=("ui_rmlui",), is_graphics=True),
    "window_shell": ModuleSpec("window_shell", required=("kernel",), is_graphics=True),
    "dascript_aot_nano": ModuleSpec("dascript_aot_nano", required=("kernel",)),
    "dascript_interpreter": ModuleSpec("dascript_interpreter", required=("kernel",)),
    "dascript_frontend": ModuleSpec("dascript_frontend", required=("kernel",)),
    "dascript_serialized_reader": ModuleSpec("dascript_serialized_reader", required=("kernel",)),
    "dascript_jit": ModuleSpec("dascript_jit", required=("dascript_interpreter",)),
    # Dev-only modules: strictly forbidden in release-* and headless profiles!
    "debug_draw": ModuleSpec("debug_draw", required=("graphics_2d",), dev_only=True, is_graphics=True),
    "ai_probe": ModuleSpec("ai_probe", required=("kernel", "scene"), dev_only=True),
    "validation_layer": ModuleSpec("validation_layer", required=("kernel",), dev_only=True),
    "mock_platform_sdk": ModuleSpec("mock_platform_sdk", required=("packaging_runtime",), dev_only=True),
}

DEV_ONLY_MODULES = frozenset(name for name, spec in MODULE_DAG.items() if spec.dev_only)

# Component -> owning module mapping so stripped-module references are caught accurately.
COMPONENT_MODULE_MAP: dict[str, str] = {
    "Sprite2D": "graphics_2d",
    "Camera2D": "graphics_2d",
    "UiDocument": "ui_rmlui",
    "DebugDrawGizmo": "debug_draw",
    "AiProbeAnchor": "ai_probe",
}

# ADR-0020 retired export targets and legacy profile names (explicit non-zero migration errors).
RETIRED_TARGETS: dict[str, dict[str, str]] = {
    "minigame_wx": {
        "reason": "ADR-0020 retired WeChat MiniGame export target and templates.",
        "migration": "Use --target web with --profile release-2d-web-static or release-2d-web-source.",
    },
    "minigame_tt": {
        "reason": "ADR-0020 retired Douyin MiniGame export target and templates.",
        "migration": "Use --target web with --profile release-2d-web-static or release-2d-web-source.",
    },
    "wechat": {
        "reason": "ADR-0020 retired WeChat MiniGame export target.",
        "migration": "Use --target web with --profile release-2d-web-static or release-2d-web-source.",
    },
    "douyin": {
        "reason": "ADR-0020 retired Douyin MiniGame export target.",
        "migration": "Use --target web with --profile release-2d-web-static or release-2d-web-source.",
    },
    "ohos": {
        "reason": "HarmonyOS NEXT (ohos) export target and templates/ohos/ removed (ADR-0024/ADR-0027 Superseded).",
        "migration": "Use supported targets (web, android, ios, windows).",
    },
    "harmonyos": {
        "reason": "HarmonyOS NEXT (ohos) export target removed (ADR-0024/ADR-0027 Superseded).",
        "migration": "Use supported targets (web, android, ios, windows).",
    },
}

RETIRED_PROFILES: dict[str, str] = {
    "release-2d-minigame-static": "release-2d-web-static",
    "release-2d-minigame-source": "release-2d-web-source",
}

RETIRED_MODULES: frozenset[str] = frozenset({"animation_fixed"})


def check_retired_target(target: str) -> None:
    """Reject ADR-0020 retired export targets with an explicit migration error."""
    if type(target) is not str:
        raise ResolveError("unknown_target", f"Unknown export target: {target!r}", {"target": target})
    info = RETIRED_TARGETS.get(target)
    if info is not None:
        raise ResolveError(
            "retired_target_adr0020",
            f"Target '{target}' retired under ADR-0020: {info['reason']} Migration: {info['migration']}",
            {
                "target": target,
                "adr": "ADR-0020",
                "recommendedTarget": "web",
                "migration": info["migration"],
            },
        )


def check_retired_profile(profile_name: str) -> None:
    """Reject ADR-0020 retired minigame profile names with an explicit migration error."""
    if type(profile_name) is not str:
        raise ResolveError("unknown_profile", f"Unknown FeatureProfile: {profile_name!r}", {"profile": profile_name})
    replacement = RETIRED_PROFILES.get(profile_name)
    if replacement is None and profile_name.startswith("release-2d-minigame-"):
        replacement = "release-2d-web-static or release-2d-web-source"
    if replacement is not None:
        raise ResolveError(
            "retired_profile_adr0020",
            f"Profile '{profile_name}' retired under ADR-0020; migrate to '{replacement}' (Web WASM + WebGL2).",
            {
                "profile": profile_name,
                "adr": "ADR-0020",
                "recommendedProfile": replacement,
            },
        )


# FeatureProfile presets (docs/packaging.md §2, ADR-0026)
FEATURE_PROFILES: dict[str, dict[str, Any]] = {
    "dev-desktop": {
        "isRelease": False,
        "scriptProfile": "interpreter-dev",
        "programRepresentation": "SourceScript",
        "allowedRepresentations": ["DataOnly", "StaticAotOnly", "SourceScript", "SerializedProgram", "WasmModule"],
        "dynamicScriptAllowed": True,
        "baseModules": [
            "foundation", "kernel", "scene", "asset_runtime", "packaging_runtime",
            "dascript_interpreter", "dascript_frontend", "graphics_2d", "vfx_2d_cpu",
            "ui_rmlui", "window_shell",
            "debug_draw", "ai_probe", "validation_layer", "mock_platform_sdk",
        ],
        "strippedModules": [],
        "forbiddenModules": [],
        "supportedTargets": ["macos", "web"],
    },
    "release-2d-web-static": {
        "isRelease": True,
        "scriptProfile": "standalone-aot-static",
        "programRepresentation": "StaticAotOnly",
        "allowedRepresentations": ["DataOnly", "StaticAotOnly"],
        "dynamicScriptAllowed": False,
        "baseModules": [
            "foundation", "kernel", "scene", "asset_runtime", "packaging_runtime",
            "dascript_aot_nano", "graphics_2d", "vfx_2d_cpu", "ui_rmlui_nofreetype",
        ],
        "strippedModules": [
            "rhi_vulkan", "rhi_metal",
            "debug_draw", "validation_layer", "ai_probe", "dascript_frontend",
            "dascript_interpreter", "dascript_jit", "mock_platform_sdk", "ui_rmlui",
        ],
        "forbiddenModules": [
            "rhi_vulkan", "rhi_metal",
            "debug_draw", "validation_layer", "ai_probe", "dascript_frontend",
            "dascript_interpreter", "dascript_jit", "mock_platform_sdk",
        ],
        "supportedTargets": ["web"],
    },
    "release-2d-web-source": {
        "isRelease": True,
        "scriptProfile": "source-hosted",
        "programRepresentation": "SourceScript",
        "allowedRepresentations": ["DataOnly", "StaticAotOnly", "SourceScript"],
        "dynamicScriptAllowed": True,
        "baseModules": [
            "foundation", "kernel", "scene", "asset_runtime", "packaging_runtime",
            "dascript_interpreter", "dascript_frontend", "graphics_2d", "vfx_2d_cpu",
            "ui_rmlui_nofreetype",
        ],
        "strippedModules": [
            "rhi_vulkan", "rhi_metal",
            "debug_draw", "validation_layer", "ai_probe", "dascript_jit", "mock_platform_sdk",
        ],
        "forbiddenModules": [
            "debug_draw", "validation_layer",
            "ai_probe", "dascript_jit", "mock_platform_sdk",
        ],
        "supportedTargets": ["web"],
    },
    "experiment-2d-serialized": {
        "isRelease": True,
        "scriptProfile": "serialized-program",
        "programRepresentation": "SerializedProgram",
        "allowedRepresentations": ["DataOnly", "StaticAotOnly", "SerializedProgram"],
        "dynamicScriptAllowed": True,
        "baseModules": [
            "foundation", "kernel", "scene", "asset_runtime", "packaging_runtime",
            "dascript_serialized_reader", "graphics_2d", "vfx_2d_cpu",
            "ui_rmlui_nofreetype",
        ],
        "strippedModules": [
            "ai_probe", "debug_draw",
            "validation_layer", "dascript_jit", "mock_platform_sdk",
        ],
        "forbiddenModules": ["ai_probe", "debug_draw", "validation_layer", "dascript_jit", "mock_platform_sdk"],
        "supportedTargets": ["web"],
    },
    "release-2d-mobile": {
        "isRelease": True,
        "scriptProfile": "aot-hybrid-mobile",
        "programRepresentation": "StaticAotOnly",
        "allowedRepresentations": ["DataOnly", "StaticAotOnly"],
        "dynamicScriptAllowed": False,
        "baseModules": [
            "foundation", "kernel", "scene", "asset_runtime", "packaging_runtime",
            "dascript_aot_nano", "graphics_2d", "vfx_2d_cpu",
            "ui_rmlui", "window_shell",
        ],
        "strippedModules": [
            "debug_draw", "ai_probe", "validation_layer", "dascript_jit",
            "dascript_frontend", "rhi_webgl2", "mock_platform_sdk",
        ],
        "forbiddenModules": [
            "debug_draw", "ai_probe", "validation_layer", "dascript_jit", "mock_platform_sdk",
            "dascript_frontend", "dascript_interpreter", "dascript_serialized_reader",
        ],
        "supportedTargets": ["android", "ios", "macos"],
    },
    "headless": {
        "isRelease": True,
        "scriptProfile": "aot-headless",
        "programRepresentation": "StaticAotOnly",
        "allowedRepresentations": ["DataOnly", "StaticAotOnly"],
        "dynamicScriptAllowed": False,
        "baseModules": [
            "foundation", "kernel", "scene", "asset_runtime", "packaging_runtime",
            "dascript_aot_nano",
        ],
        "strippedModules": [
            "rhi_vulkan", "rhi_metal", "rhi_webgl2", "graphics_2d",
            "vfx_2d_cpu", "ui_rmlui", "ui_rmlui_nofreetype",
            "window_shell",
            "debug_draw", "ai_probe", "validation_layer", "mock_platform_sdk",
        ],
        "forbiddenModules": [
            "rhi_vulkan", "rhi_metal", "rhi_webgl2", "graphics_2d",
            "vfx_2d_cpu", "ui_rmlui", "ui_rmlui_nofreetype",
            "window_shell",
            "debug_draw", "ai_probe", "validation_layer", "mock_platform_sdk",
        ],
        "supportedTargets": ["headless"],
    },
}

# Same static core as mobile; no mutable policy lists shared across presets.
FEATURE_PROFILES["release-2d-windows-static"] = {
    **deepcopy(FEATURE_PROFILES["release-2d-mobile"]),
    "supportedTargets": ["windows"],
    "scriptProfile": "standalone-aot-static",
    "forbiddenModules": [
        *FEATURE_PROFILES["release-2d-mobile"]["forbiddenModules"],
        "rhi_metal", "rhi_webgl2", "rhi_gles3", "rhi_vulkan",
    ],
}

# RFC-0014 §2.1. A numeric NVSH family is insufficient to distinguish native EGL and WebGL.
BACKEND_MODULES = {
    "WebGL2": "rhi_webgl2",
    "GLES3": "rhi_gles3",
    "Vulkan": "rhi_vulkan",
    "D3D12": "rhi_d3d12",
    "Metal": "rhi_metal",
}

# Versioned PlatformPolicy table (docs/packaging.md §3.2)

PLATFORM_POLICIES: dict[str, dict[str, Any]] = {
    "web": {
        "policyVersion": "2026.12.2",
        "gpuBackend": "WebGL2",
        "rhiModule": "rhi_webgl2",
        "abis": ["wasm32"],
        "jitAllowed": False,
        "remoteLogicAllowed": False,
        "requiresPhysicalDeviceOutsideHost": False,
        "missingEnvRecovery": "Browser GPU run requires HTTPS + COOP/COEP headers on target browser",
        "allowedRepresentations": ["DataOnly", "StaticAotOnly", "SourceScript", "SerializedProgram", "WasmModule"],
    },
    "macos": {
        "policyVersion": "2026.12.2",
        "gpuBackend": "Metal",
        "rhiModule": "rhi_metal",
        "abis": ["arm64", "x86_64"],
        "jitAllowed": False,
        "remoteLogicAllowed": False,
        "requiresPhysicalDeviceOutsideHost": True,
        "missingEnvRecovery": "Build, codesign, and notarize on macOS host with Xcode 15+ and Apple Developer ID certificate",
        "allowedRepresentations": ["DataOnly", "StaticAotOnly", "SourceScript"],
    },
    "ios": {
        "policyVersion": "2026.12.2",
        "gpuBackend": "Metal",
        "rhiModule": "rhi_metal",
        "abis": ["arm64"],
        "jitAllowed": False,
        "strictlyNoJit": True,
        "remoteLogicAllowed": False,
        "requiresPhysicalDeviceOutsideHost": True,
        "missingEnvRecovery": "Build Xcode Archive/IPA on macOS with Apple Provisioning Profile, codesign, and test on physical iOS device (Apple Review 2.5.2)",
        "allowedRepresentations": ["DataOnly", "StaticAotOnly"],
    },
    "windows": {
        "policyVersion": "2026.12.3",
        "gpuBackend": "D3D12",
        "rhiModule": "rhi_d3d12",
        "abis": ["x64"],
        "jitAllowed": False,
        "remoteLogicAllowed": False,
        "requiresPhysicalDeviceOutsideHost": False,
        "missingEnvRecovery": "Build with the approved MSVC x64, Windows SDK and DXC toolchain",
        "allowedRepresentations": ["DataOnly", "StaticAotOnly"],
    },
    "android": {
        "policyVersion": "2026.12.3",
        "backends": ("GLES3", "Vulkan"),
        "abis": ["arm64-v8a"],
        "minSdk": 29,
        "targetSdk": 34,
        "jitAllowed": False,
        "remoteLogicAllowed": False,
        "requiresPhysicalDeviceOutsideHost": True,
        "missingEnvRecovery": "Install Android NDK r26+, Gradle 8+, apksigner, and verify on physical arm64-v8a Android device",
        "allowedRepresentations": ["DataOnly", "StaticAotOnly"],
    },
    "headless": {
        "policyVersion": "2026.12.2",
        "gpuBackend": "None",
        "rhiModule": None,
        "abis": ["x86_64"],
        "jitAllowed": False,
        "remoteLogicAllowed": False,
        "requiresPhysicalDeviceOutsideHost": False,
        "missingEnvRecovery": None,
        "allowedRepresentations": ["DataOnly", "StaticAotOnly", "SourceScript"],
    },
}


def resolve_target_policy(target: str, backend: str | None = None) -> dict[str, Any]:
    """Resolve the case-sensitive graphics identity without mutating shared presets."""
    check_retired_target(target)
    if target not in PLATFORM_POLICIES:
        raise ResolveError("unknown_target", f"Unknown export target: {target}", {"target": target})
    policy = deepcopy(PLATFORM_POLICIES[target])
    if target == "headless":
        allowed = ()
    elif "backends" in policy:
        allowed = policy["backends"]
    else:
        allowed = (policy["gpuBackend"],)
    details = {"target": target, "backend": backend, "supportedBackends": list(allowed)}
    if backend is None:
        if len(allowed) > 1:
            raise ResolveError("missing_backend", f"Specify --backend for {target}: {', '.join(allowed)}", details)
    elif type(backend) is not str or backend not in allowed:
        raise ResolveError("unsupported_backend", f"Unsupported graphics target {target}/{backend}", details)
    else:
        policy.update(gpuBackend=backend, rhiModule=BACKEND_MODULES[backend])
    return policy


def check_project_target(
    project: dict[str, Any], target: str, profile: str, policy: dict[str, Any],
) -> None:
    """An explicit project declaration is a constraint, never a replacement for --backend."""
    if not isinstance(project, dict):
        raise ResolveError("invalid_project_config", "project_config must be a JSON object", {"target": target})
    expected = {
        "target": target, "profile": profile, "backend": policy["gpuBackend"],
        "backendType": policy["gpuBackend"], "gpuBackend": policy["gpuBackend"],
    }
    for name, value in expected.items():
        if name in project and project[name] != value:
            raise ResolveError(
                "project_target_conflict", f"Project {name} conflicts with {target}/{policy['gpuBackend']}",
                {"target": target, "field": name, "expected": value, "actual": project[name]},
            )


def validate_runtime_config(raw: Any) -> dict[str, Any]:
    """Validate optional project-level runtime configuration (e.g. runtime.workerThreads)."""
    if raw is None:
        return {}
    if not isinstance(raw, dict):
        raise ResolveError(
            "invalid_runtime_config",
            "'runtime' must be a JSON object",
            {"field": "runtime"},
        )
    out: dict[str, Any] = {}
    if "workerThreads" in raw:
        wt = raw["workerThreads"]
        is_valid_int = type(wt) is int and MIN_WORKER_THREADS <= wt <= MAX_WORKER_THREADS
        if not (is_valid_int or wt == "auto"):
            raise ResolveError(
                "invalid_worker_threads",
                f"runtime.workerThreads must be an integer in {MIN_WORKER_THREADS}..{MAX_WORKER_THREADS} or 'auto' (got {wt!r})",
                {
                    "field": "runtime.workerThreads",
                    "value": wt,
                    "allowedRange": [MIN_WORKER_THREADS, MAX_WORKER_THREADS],
                },
            )
        out["workerThreads"] = wt
    return out


def validate_ui_config(raw: Any) -> dict[str, Any]:
    """Validate optional project-level UI configuration (e.g. ui.defaultTheme)."""
    if raw is None:
        return {}
    if not isinstance(raw, dict):
        raise ResolveError(
            "invalid_ui_config",
            "'ui' must be a JSON object",
            {"field": "ui"},
        )
    out: dict[str, Any] = {}
    if "defaultTheme" in raw:
        theme = raw["defaultTheme"]
        if (
            not isinstance(theme, str)
            or not _UI_THEME_RE.fullmatch(theme)
            or ".." in theme
        ):
            raise ResolveError(
                "invalid_ui_theme",
                f"ui.defaultTheme must match ^[A-Za-z0-9][A-Za-z0-9._-]{{0,63}}$ without '..' (got {theme!r})",
                {"field": "ui.defaultTheme", "value": theme},
            )
        out["defaultTheme"] = theme
    return out


def validate_project_runtime_ui(project_config: dict[str, Any]) -> tuple[dict[str, Any], dict[str, Any]]:
    """Validate optional top-level runtime and ui config sections from nova.project.json."""
    return (
        validate_runtime_config(project_config.get("runtime")),
        validate_ui_config(project_config.get("ui")),
    )


def resolve_feature_profile(
    target: str, profile_name: str, project_config: dict[str, Any], *, backend: str | None = None,
) -> dict[str, Any]:
    """Resolve explicit module DAG closure, stripped modules, allowlist, and conflicts (PKG-01)."""
    check_retired_target(target)
    check_retired_profile(profile_name)
    policy = resolve_target_policy(target, backend)
    if profile_name not in FEATURE_PROFILES:
        raise ResolveError("unknown_profile", f"Unknown FeatureProfile: {profile_name}", {"profile": profile_name})
    check_project_target(project_config, target, profile_name, policy)
    runtime_cfg, ui_cfg = validate_project_runtime_ui(project_config)
    profile = FEATURE_PROFILES[profile_name]

    if target not in profile["supportedTargets"]:
        raise ResolveError(
            "empty_target_profile_intersection",
            f"Target '{target}' and FeatureProfile '{profile_name}' have an empty policy intersection",
            {"target": target, "profile": profile_name, "supportedTargets": profile["supportedTargets"]},
        )

    # Check allowed program representation intersection between profile and platform policy.
    rep_intersection = [r for r in profile["allowedRepresentations"] if r in policy["allowedRepresentations"]]
    if not rep_intersection or profile["programRepresentation"] not in policy["allowedRepresentations"]:
        raise ResolveError(
            "representation_policy_conflict",
            f"Program representation '{profile['programRepresentation']}' of profile '{profile_name}' "
            f"is forbidden by PlatformPolicy for target '{target}'",
            {
                "target": target,
                "profile": profile_name,
                "requiredRepresentation": profile["programRepresentation"],
                "policyAllowed": policy["allowedRepresentations"],
            },
        )

    raw_extra = project_config.get("extraModules", [])
    if type(raw_extra) is not list:
        raise ResolveError("invalid_project_config", "'extraModules' must be a JSON array", {"field": "extraModules"})
    requested_extra: list[str] = []
    for mod in raw_extra:
        if type(mod) is not str or not mod:
            raise ResolveError("unknown_module", f"Invalid module name {mod!r} in extraModules", {"module": mod})
        requested_extra.append(mod)
    requested_extra.sort()

    raw_switches = project_config.get("featureSwitches", {})
    if type(raw_switches) is not dict:
        raise ResolveError("invalid_feature_switch", "'featureSwitches' must be a JSON object", {"field": "featureSwitches"})
    requested_switches: dict[str, Any] = dict(raw_switches)

    switch_to_module = {
        "enableRhi": policy.get("rhiModule") or "rhi_vulkan",
        "enableUi": "ui_rmlui",
        "enableDebugDraw": "debug_draw",
        "enableAiProbe": "ai_probe",
        "enableJit": "dascript_jit",
    }
    for switch_name, enabled in sorted(requested_switches.items()):
        if type(switch_name) is not str or (switch_name not in ("spine", "compute") and switch_name not in switch_to_module):
            raise ResolveError("unknown_switch", f"Unknown feature switch: {switch_name}", {"switch": switch_name})
        if type(enabled) is not bool:
            raise ResolveError(
                "invalid_feature_switch",
                f"Feature switch '{switch_name}' must be a boolean",
                {"switch": switch_name},
            )

    # Strict JIT policy check (e.g., iOS strictly forbids JIT).
    if requested_switches.get("enableJit") and not policy.get("jitAllowed", False):
        raise ResolveError(
            "jit_forbidden_by_policy",
            f"Target '{target}' strictly forbids JIT (enableJit=true rejected)",
            {"target": target, "rule": "PlatformPolicy.jitAllowed == false"},
        )

    # Assemble seed module list from profile + platform RHI (when not headless).
    seed_modules: list[str] = list(profile["baseModules"])
    if target != "headless":
        rhi_mod = policy.get("rhiModule")
        if rhi_mod and rhi_mod not in profile["forbiddenModules"]:
            seed_modules.append(rhi_mod)

    # Check explicit feature switches and extraModules against profile forbidden/stripped sets.
    for mod in requested_extra:
        if mod in RETIRED_MODULES:
            raise ResolveError(
                "retired_module_adr0020",
                f"Module '{mod}' retired under ADR-0020; migrate animation markers to fixed-step script events",
                {"module": mod, "adr": "ADR-0020"},
            )
        if mod not in MODULE_DAG:
            raise ResolveError("unknown_module", f"Unknown requested module '{mod}'", {"module": mod})
        seed_modules.append(mod)

    for switch_name, enabled in sorted(requested_switches.items()):
        if not enabled:
            continue
        if switch_name == "spine":
            if target == "headless":
                raise ResolveError(
                    "spine_headless_forbidden",
                    "Spine cannot be enabled on headless target",
                    {"target": target, "switch": "spine"},
                )
            continue
        if switch_name == "compute":
            if policy["gpuBackend"] in ("WebGL2", "GLES3", "None", "Null"):
                raise ResolveError(
                    "compute_unsupported_backend",
                    f"Compute cannot be enabled on target '{target}' backend '{policy['gpuBackend']}'",
                    {"target": target, "backend": policy["gpuBackend"], "switch": "compute"},
                )
            continue
        seed_modules.append(switch_to_module[switch_name])

    # Validate forbidden modules & dev-tool leakage in release profiles.
    forbidden = set(profile["forbiddenModules"])
    for mod in seed_modules:
        if mod in forbidden:
            raise ResolveError(
                "contradictory_feature_switch",
                f"Module '{mod}' conflicts with FeatureProfile '{profile_name}' (forbidden/stripped)",
                {"profile": profile_name, "target": target, "conflictingModule": mod, "rule": "profile.forbiddenModules"},
            )
        if profile["isRelease"] and mod in DEV_ONLY_MODULES:
            raise ResolveError(
                "dev_module_in_release",
                f"Dev-only module '{mod}' cannot be enabled in release profile '{profile_name}'",
                {"profile": profile_name, "conflictingModule": mod, "rule": "release_strips_dev_only"},
            )

    # Compute transitive required closure + validate pairwise conflicts and cycles.
    enabled_set: set[str] = set()
    ordered: list[str] = []
    visiting: list[str] = []

    def _visit(mod_name: str) -> None:
        if mod_name in enabled_set:
            return
        if mod_name in visiting:
            cycle = " -> ".join(visiting[visiting.index(mod_name):] + [mod_name])
            raise ResolveError("module_cycle", f"Cyclic module dependency: {cycle}", {"cycle": cycle})
        if mod_name not in MODULE_DAG:
            raise ResolveError("unknown_module", f"Unknown module in DAG: {mod_name}", {"module": mod_name})
        if mod_name in forbidden:
            raise ResolveError(
                "transitive_forbidden_module",
                f"Transitive dependency '{mod_name}' is forbidden by profile '{profile_name}'",
                {"profile": profile_name, "conflictingModule": mod_name},
            )
        visiting.append(mod_name)
        for req in MODULE_DAG[mod_name].required:
            _visit(req)
        visiting.pop()
        enabled_set.add(mod_name)
        ordered.append(mod_name)

    for mod in seed_modules:
        _visit(mod)

    # Check the transitive closure as well as direct feature switches.
    actual_rhi = enabled_set.intersection(BACKEND_MODULES.values())
    expected_rhi = {policy["rhiModule"]} if policy["rhiModule"] else set()
    if actual_rhi != expected_rhi:
        raise ResolveError(
            "rhi_module_conflict", f"Invalid RHI selection for {target}/{policy['gpuBackend']}",
            {"target": target, "expected": sorted(expected_rhi), "actual": sorted(actual_rhi)},
        )

    # Check pairwise conflicts inside enabled closure.
    for mod in ordered:
        for conflict in MODULE_DAG[mod].conflicts:
            if conflict in enabled_set:
                raise ResolveError(
                    "module_conflict",
                    f"Modules '{mod}' and '{conflict}' conflict inside profile '{profile_name}'",
                    {"moduleA": mod, "moduleB": conflict, "profile": profile_name},
                )

    stripped = sorted(m for m in MODULE_DAG if m not in enabled_set)

    # Check project scene component references against stripped modules unless explicit StripPolicy exists.
    raw_strip_policy = project_config.get("stripPolicy", {})
    if type(raw_strip_policy) is not dict:
        raise ResolveError("invalid_project_config", "'stripPolicy' must be a JSON object", {"field": "stripPolicy"})
    strip_policy: dict[str, str] = {}
    invalid_strip_entries: list[tuple[str, str]] = []
    for comp_key, action_val in raw_strip_policy.items():
        if type(comp_key) is not str or type(action_val) is not str:
            raise ResolveError(
                "invalid_project_config",
                f"Invalid stripPolicy entry {comp_key!r}: {action_val!r}",
                {"field": "stripPolicy"},
            )
        if action_val in ("remove", "replace_placeholder"):
            strip_policy[comp_key] = action_val
        else:
            invalid_strip_entries.append((comp_key, action_val))

    raw_scenes = project_config.get("scenes", [])
    if type(raw_scenes) is not list:
        raise ResolveError("invalid_project_config", "'scenes' must be a JSON array", {"field": "scenes"})
    stripped_replacements: list[dict[str, str]] = []
    violations: list[dict[str, str]] = []
    for scene in raw_scenes:
        if type(scene) is not dict:
            raise ResolveError("invalid_project_config", "Each entry in 'scenes' must be a JSON object", {"field": "scenes"})
        scene_path = scene.get("path", "<unknown_scene>")
        if type(scene_path) is not str:
            raise ResolveError("invalid_project_config", "Scene 'path' must be a string", {"field": "scenes.path"})
        raw_comps = scene.get("components", [])
        if type(raw_comps) is not list:
            raise ResolveError("invalid_project_config", "Scene 'components' must be a JSON array", {"field": "scenes.components"})
        for comp in raw_comps:
            if type(comp) is not str:
                raise ResolveError("invalid_project_config", f"Scene component must be a string (got {comp!r})", {"field": "scenes.components"})
            owner_mod = COMPONENT_MODULE_MAP.get(comp)
            if owner_mod and owner_mod not in enabled_set:
                action = strip_policy.get(comp)
                if action in ("remove", "replace_placeholder"):
                    stripped_replacements.append(
                        {"scene": scene_path, "component": comp, "module": owner_mod, "policy": action}
                    )
                else:
                    violations.append(
                        {
                            "scene": scene_path,
                            "component": comp,
                            "strippedModule": owner_mod,
                            "rule": f"Component '{comp}' requires stripped module '{owner_mod}' without StripPolicy",
                        }
                    )

    if violations:
        paths = ", ".join(f"{v['scene']}:{v['component']}({v['strippedModule']})" for v in violations)
        raise ResolveError(
            "stripped_module_referenced",
            f"Project references components from stripped modules without StripPolicy: {paths}",
            {"violations": violations, "profile": profile_name, "target": target},
        )

    if invalid_strip_entries:
        comp_key, action_val = invalid_strip_entries[0]
        raise ResolveError(
            "invalid_project_config",
            f"Invalid stripPolicy entry {comp_key!r}: {action_val!r}",
            {"field": "stripPolicy"},
        )

    # Build LTO/dead-strip retention allowlist (docs/packaging.md §2.1).
    def _str_list(field_name: str, default: list[str]) -> list[str]:
        val = project_config.get(field_name, default)
        if type(val) is not list or any(type(item) is not str for item in val):
            raise ResolveError(
                "invalid_project_config",
                f"'{field_name}' must be an array of strings",
                {"field": field_name},
            )
        return sorted(set(val))

    allowlist = {
        "reflectionTypes": _str_list("reflectionTypes", ["Transform2D", "Sprite2D"]),
        "aotBindings": _str_list("aotBindings", ["nova_gameplay_tick", "nova_hud_bind"]),
        "stringReferencedAssets": _str_list("stringAssets", ["content/bootstrap.pak"]),
    }

    capability_table = {
        "target": target,
        "profile": profile_name,
        "isRelease": profile["isRelease"],
        "scriptProfile": profile["scriptProfile"],
        "programRepresentation": profile["programRepresentation"],
        "allowedRepresentations": rep_intersection,
        "dynamicScriptAllowed": bool(profile["dynamicScriptAllowed"]),
        "jitAllowed": bool(policy.get("jitAllowed", False)),
        "gpuBackend": policy["gpuBackend"],
        "abis": list(policy["abis"]),
        "policyVersion": policy["policyVersion"],
        "hasDebugDraw": "debug_draw" in enabled_set,
        "hasAiProbe": "ai_probe" in enabled_set,
        "hasValidationLayer": "validation_layer" in enabled_set,
        "hasMockPlatformSdk": "mock_platform_sdk" in enabled_set,
    }

    result: dict[str, Any] = {
        "target": target,
        "profile": profile_name,
        "policyVersion": policy["policyVersion"],
        "enabledModules": ordered,
        "strippedModules": stripped,
        "strippedReplacements": stripped_replacements,
        "allowlist": allowlist,
        "capabilityTable": capability_table,
    }
    if runtime_cfg:
        result["runtimeConfig"] = runtime_cfg
    if ui_cfg:
        result["uiConfig"] = ui_cfg
    return result
