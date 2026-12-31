"""TASK-006-03 / C26. Audit a frozen Web and Android development batch."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from hashlib import sha256
import json
import math
import os
from pathlib import Path
import platform
import re
import runpy
import shutil
import subprocess
import sys
import time
import uuid
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[2]
TEMP = Path("C:/AA/.temp/NovaEngine")
TASK = TEMP / "TASK-006-03"
DEFAULT_TC = TEMP / "TASK-008-03/toolchain"
COMBINED_DIR = TEMP / "M0-WEBGL-COMBINED"
COMBINED_JOINED_SEAL = "61f1da3861cd7be4b611b16e399019c541bed425c0ba56a1e51e08c597197812"
COMBINED_ACTIVE_SEAL = "2163233110ba73e1da70dfd204e987674d82f6197306e3ddda930490dddfb175"
# The historical joined experiment and today's standalone swap have separate seals.
C41_SWAP_SEAL = "c059816273673753214ffb74db7b8a51825b39c7bed68456a8ed71305f6943fa"
C41_HISTORICAL_SEALS = {
    COMBINED_ACTIVE_SEAL,
    "fd1bc7c99f41c14e0354849f922c84e9aeda052d5debcfa1d0ec57a4eb783621",
}
COMBINED_REPORT_HASHES = {
    "swap-2/swap.json": "3a170af83189f476c148e35696e1cb0a966e495cacb4f5830186c798513c4d20",
    "cost/summary.json": "c3c32ad562cafa99d38d9cbe36f408c2b4aec150d72944055d4d757bdb2824d3",
    "cost/packages.json": "0a4dc38103fafeee495cc78efc361cf20e5b0b502b66c7e989d0ee936ab208f9",
}
MISSING = "NOT_PASSED_MISSING_DEVICE_EVIDENCE"
PROFILES = ("wasm-2d",)
ROOT_STEPS = ("configure", "build", "discover", "ctest", "validate")
TEST_OPTIONS = ("ASSET", "INPUT", "AI_PROBE", "DIAGNOSTICS", "PACKAGING", "VFX", "SCRIPT_CAPACITY")
REQUIRED_LIBS = {"libnova_rhi.a", "libnova_camera_2d.a", "libnova_renderer_2d.a", "libnova_headless_driver.a"}
CORE_SUITES = {name: f"tests/{name}/verify.py" for name in (
    "rhi", "runtime", "blind", "diagnostics", "export", "reload", "bundle")}
CORE_SUITES.update(fuzz04="tests/runtime/verify_fuzz04.py")
PLATFORM_SUITES = {
    "web_host": "tests/web_host/verify.py",
    "ui": "tests/ui/verify.py",
    "reload_dascript": "tests/reload_dascript/verify.py",
    "android": "tests/android/verify.py",
    "rhi_gles3": "tests/rhi_gles3/verify.py",
    "vulkan_android": "tests/vulkan_android/verify.py",
    "device": "tests/device/verify.py",
    "final_device": "tests/final-device/verify.py",
}
# Additional checks are mandatory for the new batch. No historical batch is reclassified.
SPECIAL_SUITES = {
    "render2d_gpu": "tests/render2d_gpu/verify.py",
    "dascript_aot": "tests/dascript_aot/verify.py",
    "c41_swap": "tests/c41_swap/verify.py",
    "e2e_script_ui": "tests/e2e_script_ui/verify.py",
    "entity_handle_compat": "tests/entity_handle_compat/verify.py",
    "abi_compat": "tests/abi_compat/verify.py",
}
# Wave 3 & SPEC-009 industrial suites independently verified and promoted into the final-review registry.
INDUSTRIAL_SUITES = {
    "check01_batcher_gpu": "tests/check01_batcher_gpu/verify.py",
    "check02_asset_evict": "tests/check02_asset_evict/verify.py",
    "check03_bundle_peak": "tests/check03_bundle_peak/verify.py",
    "check04_job_gameplay": "tests/check04_job_gameplay/verify.py",
    "probe08_gpu": "tests/probe08_gpu/verify.py",
    "wasm_budget_2d": "tests/wasm_budget_2d/verify.py",
    "shader_runtime": "tests/shader_runtime/verify.py",
    "soak_2d_lifecycle": "tests/soak_2d_lifecycle/verify.py",
    "ui_window_stack": "tests/ui_window_stack/verify.py",
    "runtime_2d": "engine/runtime_2d/verify.py",
    "sust01_container_san": "tests/sust01_container_san/verify.py",
    "sust03_compat_migration": "tests/sust03_compat_migration/verify.py",
    "sust04_crash_diag": "tests/sust04_crash_diag/verify.py",
    "wire03_rendergraph_2d": "tests/wire03_rendergraph_2d/verify.py",
    "wire05_shader_prewarm": "tests/wire05_shader_prewarm/verify.py",
    "wire07_generated_bindings": "tests/wire07_generated_bindings/verify.py",
    "data01_cook_runtime": "tests/data01_cook_runtime/verify.py",
    "data03_ui_autobind": "tests/data03_ui_autobind/verify.py",
    "bud02_memory_attribution": "tests/bud02_memory_attribution/verify.py",
}
# Keep the ledger schema stable for independently scheduled evidence.
SEPARATE_EVIDENCE_SUITES = {}
RESERVED_SUITES = {}
SUITES = {**CORE_SUITES, **PLATFORM_SUITES, **SPECIAL_SUITES, **INDUSTRIAL_SUITES}

# Dual-gate governance modes:
#   engineering -> exit 0 iff engineering_regression_gate passes (while marking product_release_gate=BLOCKED)
#   release     -> fail-closed: exit 0 iff BOTH engineering_regression_gate=pass AND product_release_gate=approved
GATE_MODES = ("engineering", "release")
EXIT_OK = 0
EXIT_ENGINEERING_FAIL = 1
EXIT_RELEASE_BLOCKED = 2

OUTSIDE_BATCH_CATEGORIES = (
    "covered_by_parent_suite",
    "device_or_external_blocked",
    "legacy_or_manual_probe",
    "uncategorized",
)
# Explicit attribution for every non-registered verifier script in the repository so uncategorized == 0.
OUTSIDE_BATCH_CLASSIFICATION = {
    # SPEC-011 replays need independent evidence. Inventory alone grants no execution credit.
    "tests/refactor/acceptance/placement/verify_intent.py": (
        "device_or_external_blocked",
        "The two-card exercise requires the pinned placement run and original disk receipts",
    ),
    "tests/refactor/consumer/reopen/verify.py": (
        "device_or_external_blocked",
        "The 28-step asset replay requires frames and receipts recorded by the sample game",
    ),
    "tests/refactor/edits/verify_merge.py": (
        "device_or_external_blocked",
        "RFEDIT-03 requires pinned edit captures and the independent host readback",
    ),
    "tests/refactor/targets/ios/handoff/verify.py": (
        "device_or_external_blocked",
        "The iOS source handoff check requires a pinned Windows host run",
    ),
    "tests/refactor/targets/web/verify.py": (
        "device_or_external_blocked",
        "Desktop Web replay requires the installed files and original event pin",
    ),
    "tests/refactor/targets/web/verify_mobile.py": (
        "device_or_external_blocked",
        "Mobile Web replay requires pinned desktop and Android WebView captures",
    ),
    "tools/authoring/verify.py": (
        "legacy_or_manual_probe",
        "RFC-0022 runs the standalone authoring example in a fresh external directory",
    ),
    # SPEC-010 consumers take separately produced inputs. These rows grant no execution credit.
    "ci/library/verify_host.py": (
        "device_or_external_blocked",
        "SPEC-010 host regression requires external SDK, content fixtures, pinned history and host toolchains",
    ),
    "ci/library/verify_game.py": (
        "device_or_external_blocked",
        "SPEC-010 CPU game regression requires an x64 MSVC developer shell, the Windows SDK and .NET 10",
    ),
    "tests/library/starfall/flight/verify.py": (
        "device_or_external_blocked",
        "TEST-010-05/06 flight frames require a .NET 10 SDK and run separately through ci/library/verify_game.py",
    ),
    "tests/library/language/desktop/verify_changes.py": (
        "legacy_or_manual_probe",
        "TASK-010-06 managed edit and SDK mismatch check requires an existing desktop consumer build",
    ),
    "tests/library/language/web/verify.py": (
        "device_or_external_blocked",
        "TASK-010-06 Node replay requires a separately published browser-wasm sample and its pinned manifest",
    ),
    "tests/library/platform/windows/verify.py": (
        "device_or_external_blocked",
        "LBSHIP-01 needs a pinned Windows application and an interactive D3D12 desktop or its recorded run",
    ),
    "tests/library/platform/android/verify_apk.py": (
        "device_or_external_blocked",
        "LBSHIP-04 offline APK verifier needs a pinned Android arm64 build; physical Android device runs remain required",
    ),
    "tests/library/platform/android/verify_gles3_log.py": (
        "device_or_external_blocked",
        "LBSHIP-04 Android GLES3/host log verifier requires captured physical Android ARM64 NOVA_ANDROID streams",
    ),
    "tests/library/platform/android/verify_vulkan_caps.py": (
        "device_or_external_blocked",
        "LBSHIP-04 Vulkan capability checks need the complete two-launch Android log with NOVA_VK_CAPS "
        "and one recovery. The log alone cannot prove device identity or coverage of another Vulkan tier.",
    ),
    "tests/library/platform/android/verify_vulkan_log.py": (
        "device_or_external_blocked",
        "LBSHIP-04 Android Vulkan/host log verifier requires captured physical Android ARM64 NOVA_VULKAN and NOVA_ANDROID streams",
    ),
    "tests/library/platform/android/repeat/verify_repeat.py": (
        "device_or_external_blocked",
        "LBSHIP-04 five-recovery replay needs a pinned package, report, log, collector and baseline digests, "
        "device serial and recorded ADB port. One process cannot satisfy the two-launch device matrix.",
    ),
    "tests/library/platform/android/runtime_provenance/verify.py": (
        "device_or_external_blocked",
        "LBSHIP-04 Android arm64 runtime checks need pinned package and source receipts, a .NET 10 root "
        "and package cache. Matching APK inputs cannot establish signing or device execution.",
    ),
    "tests/library/platform/ios/verify_ipa.py": (
        "device_or_external_blocked",
        "LBSHIP-02 offline IPA verifier needs a pinned macOS/Xcode 27+ iOS arm64 Metal build; physical iOS device runs remain required",
    ),
    "tests/library/platform/mobile_web/verify_mobile.py": (
        "device_or_external_blocked",
        "LBSHIP-05 mobile browser verifier needs frozen LBSHIP-03 matrix and physical Android Chrome + iOS Safari runs",
    ),
    "tests/library/platform/windows/runtime_provenance/verify.py": (
        "device_or_external_blocked",
        "LBSHIP-01 Windows CoreCLR runtime provenance verifier needs an out-of-repo shipping app directory, "
        "pinned manifest digest, and matching official .NET 10 runtime installation root",
    ),
    "tests/library/resources/graphics/verify.py": (
        "device_or_external_blocked",
        "TASK-010-10 checks captured Windows and Web graphics runs against their original builds",
    ),
    "tests/library/trace/verify.py": (
        "device_or_external_blocked",
        "LBTRACE-01 offline replay requires both platform captures, matching consumer builds and fixture data",
    ),
    "tests/library/trace/updates/verify.py": (
        "device_or_external_blocked",
        "LBTRACE-02 offline replay requires paired update sessions, builds and the matching resource versions",
    ),
    # Covered by root 30/30 CTest profiles, CI clean-build orchestrator, or registered parent suites:
    "ci/verify_clean_build.py": (
        "covered_by_parent_suite",
        "CI clean-checkout orchestrator covering docs, scripts, project_builder, final-review, ci, wasm-2d 30/30 CTest, and optional runtime_2d integration",
    ),
    "engine/asset/verify.py": (
        "covered_by_parent_suite",
        "covered by wasm-2d root CTest (nova_asset_tests, nova_asset_purity_probe) and check02_asset_evict",
    ),
    "engine/camera/2d/verify.py": (
        "covered_by_parent_suite",
        "covered by wasm-2d root CTest (nova_camera_2d_tests, nova_camera_2d_purity_probe)",
    ),
    "engine/input/verify.py": (
        "covered_by_parent_suite",
        "covered by wasm-2d root CTest (nova_input_tests, nova_input_purity_probe) and runtime_2d",
    ),
    "engine/localization/verify.py": (
        "covered_by_parent_suite",
        "covered by wasm-2d root CTest (nova_localization_tests, nova_localization_purity_probe) and runtime_2d",
    ),
    "engine/modules/dascript/verify.py": (
        "covered_by_parent_suite",
        "covered by reload_dascript, dascript_aot, e2e_script_ui, and runtime_2d",
    ),
    "engine/reflection/verify.py": (
        "covered_by_parent_suite",
        "covered by wasm-2d root CTest (nova_reflection_tests, nova_extension_tests) and abi_compat",
    ),
    "engine/rendering/renderer_2d/verify.py": (
        "covered_by_parent_suite",
        "covered by wasm-2d root CTest (nova_renderer_2d_tests, nova_renderer_2d_purity_probe), render2d_gpu, and check01_batcher_gpu",
    ),
    "engine/rendering/rhi/backends/webgl2/verify.py": (
        "covered_by_parent_suite",
        "covered by rhi, render2d_gpu, check01_batcher_gpu, and runtime_2d",
    ),
    "engine/rendering/rhi/verify.py": (
        "covered_by_parent_suite",
        "covered by wasm-2d root CTest (nova_rhi_tests, nova_render_core_tests) and rhi",
    ),
    "engine/scene/verify.py": (
        "covered_by_parent_suite",
        "covered by wasm-2d root CTest (nova_scene_tests) and soak_2d_lifecycle",
    ),
    "shells/headless/verify.py": (
        "covered_by_parent_suite",
        "covered by wasm-2d root CTest (nova_headless_tests) and runtime",
    ),
    "tests/vfx2d/verify.py": (
        "covered_by_parent_suite",
        "covered by wasm-2d root CTest (nova_vfx2d_tests, nova_vfx_purity_probe)",
    ),
    "tools/asset_baker/verify.py": (
        "covered_by_parent_suite",
        "covered by data01_cook_runtime and export suites",
    ),
    "tools/binding_generator/verify_generated.py": (
        "covered_by_parent_suite",
        "covered by abi_compat and entity_handle_compat",
    ),
    "tools/shader_compiler/verify.py": (
        "covered_by_parent_suite",
        "covered by shader_runtime",
    ),
    # External sealed archive / physical-device or open-defect gated harnesses:
    "tests/asan_native/verify.py": (
        "device_or_external_blocked",
        "N02 independent Windows x64 MSVC ASan runner requires the native runtime, separate from mandatory Web sanitizers",
    ),
    "shells/windows_dx12/tests/verify_windows.py": (
        "device_or_external_blocked",
        "N02 Win32 interactive desktop and D3D12 hardware required for the window smoke test and DXGI probe",
    ),
    "probes/combined/verify.py": (
        "device_or_external_blocked",
        "M0 joined WebGL2 shell generator tied to sealed external archive M0-WEBGL-COMBINED; audited by combined_shells()",
    ),
    "probes/cost/verify.py": (
        "device_or_external_blocked",
        "59-session Chrome cost harness tied to sealed external archive M0-WEBGL-COMBINED; audited by combined_shells()",
    ),
    "probes/new-game/verify.py": (
        "device_or_external_blocked",
        "M0 SWAP-01..04 harness operating on sealed external archive M0-WEBGL-COMBINED; superseded in-batch by c41_swap",
    ),
    "tests/final-review/verify_inputs.py": (
        "legacy_or_manual_probe",
        "Manual post-archive source identity check across clean, Chrome and review batches. "
        "The aggregator runs test_verify_inputs.py.",
    ),
    # Legacy M0 probes & on-demand deep hardening/stress suites (opt-in via --extra-suite):
    "probes/foundation/verify.py": (
        "legacy_or_manual_probe",
        "Historical M0 TEST-001-09 foundation/STL probe; superseded by check_docs.py and root CTest purity probes",
    ),
    "tests/ai_probe/verify.py": (
        "legacy_or_manual_probe",
        "Standalone Wave 3 AI Probe C24 telemetry coverage verifier (opt-in via --extra-suite; core ai_probe is also covered by wasm-2d root CTest and blind)",
    ),
    "tests/asset_stress/verify.py": (
        "legacy_or_manual_probe",
        "On-demand asset concurrency and incremental baker stress suite (opt-in via --extra-suite)",
    ),
    "tests/authoring/verify.py": (
        "legacy_or_manual_probe",
        "Standalone M4 QA-01..03 authoring pipeline probe (opt-in via --extra-suite)",
    ),
    "tests/e2e_asset_bake/verify.py": (
        "legacy_or_manual_probe",
        "On-demand 4-subsystem authoring/bake E2E integration suite (opt-in via --extra-suite)",
    ),
    "tests/harden_ai_probe/verify.py": (
        "legacy_or_manual_probe",
        "On-demand AI probe hardening and property regression suite (opt-in via --extra-suite)",
    ),
    "tests/harden_camera2d/verify.py": (
        "legacy_or_manual_probe",
        "On-demand Camera2D hardening and property regression suite (opt-in via --extra-suite)",
    ),
    "tests/harden_containers/verify.py": (
        "legacy_or_manual_probe",
        "On-demand Foundation containers and SparseSet hardening suite (opt-in via --extra-suite)",
    ),
    "tests/harden_diag/verify.py": (
        "legacy_or_manual_probe",
        "On-demand diagnostics and profiler hardening suite (opt-in via --extra-suite)",
    ),
    "tests/harden_export/verify.py": (
        "legacy_or_manual_probe",
        "On-demand packaging manifest and Ed25519 hardening suite (opt-in via --extra-suite)",
    ),
    "tests/harden_handles/verify.py": (
        "legacy_or_manual_probe",
        "On-demand generational handles and pools hardening suite (opt-in via --extra-suite)",
    ),
    "tests/harden_input/verify.py": (
        "legacy_or_manual_probe",
        "On-demand input action system hardening suite (opt-in via --extra-suite)",
    ),
    "tests/harden_kernel/verify.py": (
        "legacy_or_manual_probe",
        "On-demand kernel DAG and lifecycle hardening suite (opt-in via --extra-suite)",
    ),
    "tests/harden_math/verify.py": (
        "legacy_or_manual_probe",
        "On-demand Foundation math hardening suite (opt-in via --extra-suite)",
    ),
    "tests/harden_pal/verify.py": (
        "legacy_or_manual_probe",
        "On-demand PAL clock/input/file/lifecycle hardening suite (opt-in via --extra-suite)",
    ),
    "tests/harden_reflection/verify.py": (
        "legacy_or_manual_probe",
        "On-demand Reflection ClassDB and Variant hardening suite (opt-in via --extra-suite)",
    ),
    "tests/harden_rhi_null/verify.py": (
        "legacy_or_manual_probe",
        "On-demand RHI NullDevice validation guards hardening suite (opt-in via --extra-suite)",
    ),
    "tests/harden_strings/verify.py": (
        "legacy_or_manual_probe",
        "On-demand Foundation strings and UTF-8 hardening suite (opt-in via --extra-suite)",
    ),
    "tests/harden_ui_layout/verify.py": (
        "legacy_or_manual_probe",
        "On-demand UI model/binding and layout hardening suite (opt-in via --extra-suite)",
    ),
    "tests/harden_kernel/verify_fixed_step.py": (
        "legacy_or_manual_probe",
        "Standalone C04 WASM fixed-step matrix, run separately from the baseline kernel verifier",
    ),
    "tests/industrial_budget/verify.py": (
        "legacy_or_manual_probe",
        "Offline industrial budget diagnostics suite (TASK-009-04-prep; never changes performance gate, opt-in via --extra-suite)",
    ),
    "tests/job_stress/verify.py": (
        "legacy_or_manual_probe",
        "On-demand 500-round multi-core job barrier stress suite (opt-in via --extra-suite)",
    ),
    "tests/loc_bidi/verify.py": (
        "legacy_or_manual_probe",
        "On-demand localization BiDi sanitizer stress suite (opt-in via --extra-suite)",
    ),
    "tests/memory_domains/verify.py": (
        "legacy_or_manual_probe",
        "On-demand memory domains, arenas, and OOM hardening suite (opt-in via --extra-suite)",
    ),
    "tests/scene_stress/verify.py": (
        "legacy_or_manual_probe",
        "On-demand multi-world 50K scene stress suite (opt-in via --extra-suite)",
    ),
    "tests/reload_dascript/verify_web_reload.py": (
        "device_or_external_blocked",
        "Requires an exported Web interpreter game, script source, field ID and Chrome for live reload",
    ),
    "tests/reload_dascript/verify_world_bridge.py": (
        "legacy_or_manual_probe",
        "Standalone G14 / WP-12 WorldCtx parity and sanitizer checks, run separately from reload_dascript",
    ),
    "tests/shader_stress/verify.py": (
        "legacy_or_manual_probe",
        "On-demand shader compiler boundary stress suite (opt-in via --extra-suite)",
    ),
    "tests/stress_hot_reload/verify.py": (
        "legacy_or_manual_probe",
        "On-demand 50-cycle daScript hot-reload torture suite (opt-in via --extra-suite)",
    ),
    "tests/stress_multiworld/verify.py": (
        "legacy_or_manual_probe",
        "On-demand multi-world out-of-order teardown stress suite (opt-in via --extra-suite)",
    ),
    "tests/stress_unicode_i18n/verify.py": (
        "legacy_or_manual_probe",
        "On-demand Unicode/i18n endurance stress suite (opt-in via --extra-suite)",
    ),
    "tests/stress_wasm_oom/verify.py": (
        "legacy_or_manual_probe",
        "On-demand capped WASM OOM endurance stress suite (opt-in via --extra-suite)",
    ),
    "tests/vfx_stress/verify.py": (
        "legacy_or_manual_probe",
        "On-demand VFX2D high-throughput boundary stress suite (opt-in via --extra-suite)",
    ),
    # 2D Presentation, VFX & Runtime2D TD-014..022 standalone package verification suites (opt-in via --extra-suite):
    "tests/presentation/contracts/verify_contracts.py": (
        "legacy_or_manual_probe",
        "Standalone P00 presentation/VFX canonical golden vector and schema contract verifier (opt-in via --extra-suite)",
    ),
    "tests/presentation/P02/verify.py": (
        "legacy_or_manual_probe",
        "Standalone P02 unified v2/v3 shader container reader and TD-019 pass verifier (opt-in via --extra-suite)",
    ),
    "tests/presentation/P03/verify.py": (
        "device_or_external_blocked",
        "Standalone P03 Spine private bridge gate verifier; live official spine-cpp 4.2 vendor runtime parity requires admitted vendor checkout",
    ),
    "tests/presentation/P04/verify.py": (
        "legacy_or_manual_probe",
        "Standalone P04 scene presentation hierarchy, PrefabTree NPTR v1, and object pool verifier (opt-in via --extra-suite)",
    ),
    "tests/presentation/P07/verify.py": (
        "legacy_or_manual_probe",
        "Standalone P07 presentation asset catalog NPAC/NBL1/NSM1/NAT2/NPTR/NEF1 reader verifier (opt-in via --extra-suite)",
    ),
    "tests/presentation/P08/verify.py": (
        "legacy_or_manual_probe",
        "Standalone P08 shader compiler reflection, unified v3 container, and fragment verifier (opt-in via --extra-suite)",
    ),
    "tests/presentation/P09/verify.py": (
        "legacy_or_manual_probe",
        "Standalone P09 presentation asset baker NPAC/NPTR/NSM1/NEF1 cook verifier (opt-in via --extra-suite)",
    ),
    "tests/presentation/P11/verify.py": (
        "legacy_or_manual_probe",
        "Standalone P11 Renderer2D sorting groups, param pages, SpriteMask, and dual-stream verifier (opt-in via --extra-suite)",
    ),
    "tests/presentation/P12/verify.py": (
        "legacy_or_manual_probe",
        "Standalone P12 VFX NEF1 compiler and deterministic CPU reference runtime verifier (opt-in via --extra-suite)",
    ),
    "tests/presentation/P13/verify.py": (
        "legacy_or_manual_probe",
        "Standalone P13 multi-camera director, parallax, RenderTexture pool, and readback verifier (opt-in via --extra-suite)",
    ),
    "tests/presentation/P14/verify.py": (
        "legacy_or_manual_probe",
        "Standalone P14 sprite extraction, NSM1/NAT2 sub-sprites, 9-slice, and tiled verifier (opt-in via --extra-suite)",
    ),
    "tests/presentation/P15/verify.py": (
        "legacy_or_manual_probe",
        "Standalone P15 shared trail/ribbon/line dynamic mesh and Painter2D geometry verifier (opt-in via --extra-suite)",
    ),
    "tests/presentation/P16/verify.py": (
        "device_or_external_blocked",
        "Standalone P16 Spine 2D bridge verifier; verified against P03 ContractMock while official spine-cpp 4.2 vendor admission is pending",
    ),
    "tests/presentation/P17/verify.py": (
        "legacy_or_manual_probe",
        "Standalone P17 analytic GPU particle curve-table, birth-page, and Slang verifier (opt-in via --extra-suite)",
    ),
    "tests/presentation/P18/verify.py": (
        "device_or_external_blocked",
        "Standalone P18 GPU compute RHI protocol and reflection verifier; live Vulkan/D3D12/Metal compute dispatch requires hardware GPU run",
    ),
    "tests/presentation/P18/verify_d3d12_hw.py": (
        "device_or_external_blocked",
        "Standalone P18 live Windows D3D12 hardware compute, ExecuteIndirect, P19 compaction, and windows_dx12 shell verifier (requires D3D12 GPU hardware)",
    ),
    "tests/presentation/P19/verify.py": (
        "device_or_external_blocked",
        "Standalone P19 stateful GPU compute particle runtime and Slang/SPIR-V verifier; live hardware GPU compute execution requires target GPU",
    ),
    "tests/presentation/P20/verify.py": (
        "legacy_or_manual_probe",
        "Standalone P20 RmlUi presentation bridge and dynamic UI geometry verifier (opt-in via --extra-suite)",
    ),
    "tests/presentation/P21/verify.py": (
        "legacy_or_manual_probe",
        "Standalone P21 script dual-bridge (Interpreter + NanoAOT) and TD-017 parity verifier (opt-in via --extra-suite)",
    ),
    "tests/presentation/P22/verify.py": (
        "legacy_or_manual_probe",
        "Standalone P22 presentation quality tiers, hysteresis, and telemetry verifier (opt-in via --extra-suite)",
    ),
    "tests/presentation/P24/verify.py": (
        "device_or_external_blocked",
        "Standalone P24 enhanced routing (Compute + Spine) suite; live hardware Compute & official Spine vendor admission gated on external hardware/SDK",
    ),
    "tests/presentation/integration/verify.py": (
        "legacy_or_manual_probe",
        "Standalone P23 presentation assembly, TD-019 project shaderPasses, V00, and V17 integration verifier (opt-in via --extra-suite)",
    ),
    "tests/presentation/integration/verify_property_frames.py": (
        "legacy_or_manual_probe",
        "Offline property-frame comparison requires both raw D3D12 --dump-rgba runs with their original logs",
    ),
    "tests/presentation/td022_ui_memory/verify.py": (
        "legacy_or_manual_probe",
        "Standalone TD-022 UI dynamic geometry slot reuse memory benchmark and regression verifier (opt-in via --extra-suite)",
    ),
    "tests/presentation/td_runtime_chain/verify.py": (
        "covered_by_parent_suite",
        "Standalone TD-014/015/016/020 Runtime2D execution-chain verifier; covered by runtime_2d suite",
    ),
}

# Cumulative CI execution tiers aligned with docs/engineering/TESTING.md:
#   pr      -> fast deterministic commit/MR gates
#   nightly -> pr + deep regression, GPU, sanitizer, soak, benchmark & industrial suites
#   release -> nightly + full platform/device/swap release-gate matrix (same scope as 'all')
CI_TIERS = ("pr", "nightly", "release")
TIER_CHOICES = ("pr", "nightly", "release", "all")
TIER_ORDER = {"pr": 0, "nightly": 1, "release": 2, "all": 3}
GATE_TIERS = {
    "docs": "pr",
    "scripts": "pr",
    "aggregator": "pr",
    "perf_gate": "pr",
}
PROFILE_TIERS = {
    "wasm-2d": "pr",
}
SUITE_TIERS = {
    # PR / Commit Gate (fast deterministic delivery, contract, compat & offline shader checks)
    "web_host": "pr",
    "entity_handle_compat": "pr",
    "abi_compat": "pr",
    "shader_runtime": "pr",
    # Nightly Scheduled Regression (GPU, Chrome, Sanitizers, Benchmarks, Soak & Industrial Suites)
    "rhi": "nightly",
    "runtime": "nightly",
    "blind": "nightly",
    "diagnostics": "nightly",
    "export": "nightly",
    "reload": "nightly",
    "bundle": "nightly",
    "fuzz04": "nightly",
    "ui": "nightly",
    "reload_dascript": "nightly",
    "render2d_gpu": "nightly",
    "dascript_aot": "nightly",
    "e2e_script_ui": "nightly",
    "check01_batcher_gpu": "nightly",
    "check02_asset_evict": "nightly",
    "check03_bundle_peak": "nightly",
    "check04_job_gameplay": "nightly",
    "probe08_gpu": "nightly",
    "wasm_budget_2d": "nightly",
    "soak_2d_lifecycle": "nightly",
    "ui_window_stack": "nightly",
    "runtime_2d": "nightly",
    "sust01_container_san": "nightly",
    "sust03_compat_migration": "nightly",
    "sust04_crash_diag": "nightly",
    "wire03_rendergraph_2d": "nightly",
    "wire05_shader_prewarm": "nightly",
    "wire07_generated_bindings": "nightly",
    "data01_cook_runtime": "nightly",
    "data03_ui_autobind": "nightly",
    "bud02_memory_attribution": "nightly",
    # Release Mandatory Gate (full multi-platform shell, swap & device verification matrix)
    "c41_swap": "release",
    "android": "release",
    "rhi_gles3": "release",
    "vulkan_android": "release",
    "device": "release",
    "final_device": "release",
}
# Suites invoked with --output/--out <folder>/run so child cleanups/fresh-dir guards never collide with run.log.
SUBDIR_SUITES = set(PLATFORM_SUITES) | set(SPECIAL_SUITES) | set(INDUSTRIAL_SUITES) | set(RESERVED_SUITES)
# Suites that invoke Emscripten and need an isolated EM_CACHE copy.
# (industrial suites provision isolated em_cache under their output dir; seeding here is defensive.)
WASM_SUITES = {
    "web_host", "ui",
    "e2e_script_ui", "entity_handle_compat", "abi_compat",
    "wasm-2d", "rhi", "runtime", "diagnostics", "export", "reload", "bundle",
    "fuzz04", "reload_dascript", "device", "final_device",
    "render2d_gpu", "dascript_aot", "c41_swap",
    "check01_batcher_gpu", "check02_asset_evict", "check03_bundle_peak",
    "check04_job_gameplay", "probe08_gpu", "wasm_budget_2d", "shader_runtime",
    "soak_2d_lifecycle", "ui_window_stack", "runtime_2d",
    "sust01_container_san", "sust03_compat_migration",
    "sust04_crash_diag", "wire03_rendergraph_2d", "wire05_shader_prewarm",
    "wire07_generated_bindings", "data01_cook_runtime",
    "data03_ui_autobind", "bud02_memory_attribution",
}
PARALLEL_GROUPS = (
    ("runtime", "blind", "reload", "fuzz04"),
    ("reload_dascript", "android", "rhi_gles3", "vulkan_android"),
    ("ui", "e2e_script_ui", "entity_handle_compat", "abi_compat"),
    ("check03_bundle_peak", "shader_runtime", "ui_window_stack"),
    ("sust03_compat_migration", "wire07_generated_bindings", "data01_cook_runtime"),
    PROFILES,
)
# Only one browser, GPU, multi-threaded stress, or performance suite at a time.
SERIAL_SUITES = (
    "web_host",
    "rhi", "export", "bundle", "device", "final_device",
    "render2d_gpu", "dascript_aot", "c41_swap",
    "diagnostics",
    "check01_batcher_gpu", "check02_asset_evict", "check04_job_gameplay",
    "probe08_gpu", "wasm_budget_2d", "soak_2d_lifecycle",
    "runtime_2d",
    "sust01_container_san", "sust04_crash_diag",
    "wire03_rendergraph_2d", "wire05_shader_prewarm",
    "data03_ui_autobind", "bud02_memory_attribution",
)
PY = [sys.executable, "-B"]
GATES = {"docs": [*PY, "scripts/check_docs.py"],
         "scripts": [*PY, "-m", "unittest", "discover", "-s", "scripts", "-p", "test_*.py"],
         "aggregator": [*PY, "-m", "unittest", "discover", "-s", "tests/final-review",
                        "-p", "test_*.py", "-v"],
         "perf_gate": [*PY, "-m", "unittest", "discover", "-s", "ci",
                       "-p", "test_*.py", "-v"]}
EVIDENCE = {
    "M0": "probes/common probes/script probes/ui probes/shader probes/restore "
          "probes/combined probes/new-game probes/cost tests/c41_swap",
    "M1": "shells/headless engine/modules/dascript tests/runtime tests/dascript_aot "
          "tests/entity_handle_compat tests/abi_compat",
    "M2": "tests/rhi engine/rendering/renderer_2d tests/render2d_gpu",
    "M3": "tests/bundle tests/ui tests/e2e_script_ui tests/device "
          "tests/android tests/rhi_gles3 tests/vulkan_android",
    "M4": "tests/blind tests/reload tests/reload_dascript tests/diagnostics tests/export "
          "tests/final-device "
          "tests/probe08_gpu tests/shader_runtime tests/ui_window_stack "
          "tests/soak_2d_lifecycle",
    "M5": "tests/check01_batcher_gpu tests/check02_asset_evict "
          "tests/check03_bundle_peak tests/check04_job_gameplay tests/wasm_budget_2d",
    "SPEC-009": "tests/sust01_container_san tests/sust03_compat_migration tests/sust04_crash_diag "
                "tests/wire03_rendergraph_2d tests/wire05_shader_prewarm "
                "tests/wire07_generated_bindings tests/data01_cook_runtime "
                "tests/data03_ui_autobind "
                "tests/bud02_memory_attribution",
}


def tier_includes(selected_tier, item_tier):
    require(selected_tier in TIER_CHOICES, f"unknown CI tier {selected_tier}")
    require(item_tier in CI_TIERS, f"invalid item CI tier {item_tier}")
    return TIER_ORDER[item_tier] <= TIER_ORDER[selected_tier]


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def save(path, data):
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2, allow_nan=False) + "\n", encoding="utf-8")


VENDOR_LOCK = "vendor-lock.json"


def vendor_record(out):
    """Only use the local reader, never Python code from an untrusted archive."""
    path = out / VENDOR_LOCK
    require(path.resolve() == out.resolve() / VENDOR_LOCK, "redirected vendor lock")
    reader = runpy.run_path(str(ROOT / "scripts/nova_vendor_lock.py"))
    return dict(path=VENDOR_LOCK, sha256=digest(path), pins=reader["load_vendor_lock"](path))


def freeze_vendor_lock(out, source, env):
    (out / VENDOR_LOCK).write_bytes(source.read_bytes())
    record = vendor_record(out)
    cache = env.get("NOVA_DAS_CACHE_DIR") or env.get("NOVA_DAS_CACHE")
    require(cache, "--vendor-lock requires NOVA_DAS_CACHE_DIR or NOVA_DAS_CACHE")
    root = Path(cache).resolve()
    restore = Path(env.get("NOVA_RESTORE_CACHE_DIR") or root / "restore").resolve()
    reader = runpy.run_path(str(ROOT / "scripts/nova_vendor_lock.py"))
    require(reader["verify_vendor_lock"](out / VENDOR_LOCK, root, restore) == record["pins"],
            "vendor lock changed while freezing")
    env.update(NOVA_VENDOR_LOCK=str(out / VENDOR_LOCK), NOVA_DAS_CACHE=str(root),
               NOVA_DAS_CACHE_DIR=str(root), NOVA_RESTORE_CACHE_DIR=str(restore))
    inputs = read(out / "inputs.json")
    save(out / "inputs.json", dict(inputs, vendor_lock=record))
    return record


def check_budget_lock(out, command, metrics):
    plan = read(out / "plan.json")
    args = command.get("argv", [])
    deps = metrics.get("dependencies", {})
    mode = deps.get("archivePinMode", "")
    if "vendor_lock" not in plan:
        require(not mode.startswith("vendor-lock:") and "--vendor-lock" not in args,
                "unrecorded vendor lock")
        return
    # Evaluate the original command relative to its output, so moving a batch is safe.
    target = Path(args[args.index("--output") + 1])
    require(args.count("--vendor-lock") == 1 and args[-2] == "--vendor-lock"
            and Path(args[-1]) == target.parents[1] / VENDOR_LOCK
            and "--rebuild-vendor" not in args, "wrong vendor lock command")
    require(mode == f"vendor-lock:{VENDOR_LOCK}" and
            all(deps.get(key) == value for key, value in plan["vendor_lock"]["pins"].items()),
            "vendor lock disagrees with measured dependencies")


def inventory(root):
    return {p.relative_to(root).as_posix(): digest(p) for p in sorted(root.rglob("*"))
            if p.is_file() and not set(p.relative_to(root).parts) & {".git", "__pycache__"}
            and p.name != "debug.log" and p.suffix != ".pyc"}


def environment():
    inherited_cache = os.environ.get("NOVA_EM_CACHE_SEED", "").strip() or os.environ.get("EM_CACHE", "").strip()
    inherited_cfg = os.environ.get("EM_CONFIG", "").strip()
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1", PYTHONUTF8="1", PYTHONUNBUFFERED="1",
               GIT_OPTIONAL_LOCKS="0", BINARYEN_CORES="3", CMAKE_BUILD_PARALLEL_LEVEL="4")
    for key in ("EM_CACHE", "EM_FROZEN_CACHE", "EMSDK", "EMSDK_NODE", "CC", "CXX", "CMAKE_TOOLCHAIN_FILE"):
        env.pop(key, None)
    override = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    root = Path(override).resolve() if override else DEFAULT_TC
    mirror = bool(override) or root.is_dir()
    if mirror:
        em = root / "emsdk/install/emscripten"
        if not (em / "em++.bat").is_file() and (root / "emsdk/upstream/emscripten/em++.bat").is_file():
            em = root / "emsdk/upstream/emscripten"
        ninja = root if (root / "ninja.exe").is_file() else (Path(shutil.which("ninja") or str(root / "ninja.exe")).resolve().parent)
        env["NOVA_TOOLCHAIN_ROOT"] = str(root)
        cfg_path = root / "emsdk/.emscripten"
        if cfg_path.is_file():
            env["EM_CONFIG"] = str(cfg_path)
    else:
        env.pop("NOVA_TOOLCHAIN_ROOT", None)
        em_which = shutil.which("em++")
        ninja_which = shutil.which("ninja")
        if em_which and ninja_which:
            em = Path(em_which).resolve().parent
            ninja = Path(ninja_which).resolve().parent
            if inherited_cfg:
                env["EM_CONFIG"] = inherited_cfg
        else:
            root = Path("F:/")
            em = root / "emsdk/upstream/emscripten"
            ninja = root / "ninja-win"
            env["EM_CONFIG"] = str(root / "emsdk/.emscripten")
    for path in (em / "em++.bat", ninja / "ninja.exe"):
        require(path.is_file(), f"missing toolchain input {path}")
    if env.get("EM_CONFIG"):
        require(Path(env["EM_CONFIG"]).is_file(), f"missing toolchain input {env['EM_CONFIG']}")
    cache_seed = next(
        (p for p in (
            Path(inherited_cache).resolve() if inherited_cache else None,
            em / "cache",
        ) if p is not None and p.is_dir()),
        None,
    )
    if cache_seed is not None:
        env["NOVA_EM_CACHE_SEED"] = str(cache_seed)
    clean = [p for p in env["PATH"].split(os.pathsep) if p and not p.strip(' "').upper().startswith("F:")]
    prepend = [str(em), str(ninja), str(em.parent / "bin")]
    clean = [p for p in clean if "w64devkit" not in p.lower()]
    env["PATH"] = os.pathsep.join([*prepend, *clean])
    # Child drivers resolve some tools without passing env to shutil.which.
    os.environ["PATH"] = env["PATH"]
    return env, em, ninja


def freeze(out, em, ninja):
    """Copy real inputs once. Relocate only legacy literal paths, never assertions."""
    src = out / "s/ge"
    original = inventory(ROOT)
    for rel in original:
        target = src / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(ROOT / rel, target)
    copied, live = inventory(src), inventory(ROOT)
    if original != copied or original != live:
        changed = sorted(k for k in original.keys() | copied.keys() | live.keys()
                         if not original.get(k) == copied.get(k) == live.get(k))
        save(out / "freeze_failure.json", dict(status="fail", changed=changed, source=original, copy=copied))
        raise ValueError(f"source changed during freeze, use a fresh batch: {changed}")
    changes = {}
    paths = {"F:/emsdk/upstream/emscripten": em,
             "F:/emsdk/upstream/bin": em.parent / "bin", "F:/ninja-win": ninja}
    rules = {SUITES[name]: paths for name in ("diagnostics", "export", "reload", "bundle")}
    rules["tools/project_builder/nova_builder/pipeline.py"] = paths
    for rel, replacements in rules.items():
        path = src / rel
        data = path.read_bytes()
        for old, new in replacements.items():
            for literal in {old, old.replace("/", "\\")}:
                if literal.encode() in data:
                    changes.setdefault(rel, {})[literal] = new.as_posix()
                    data = data.replace(literal.encode(), new.as_posix().encode())
        path.write_bytes(data)
    frozen = inventory(src)
    batch = sha256(json.dumps(frozen, sort_keys=True).encode()).hexdigest()
    save(out / "inputs.json", dict(source=original, relocated=frozen, paths=changes, revision=batch))
    return src, frozen, batch


def command(folder, name, argv, cwd, env, timeout=1800):
    log = folder / (name + ".log")
    args = list(map(str, argv))
    started = time.monotonic()
    timed_out = False
    with log.open("wb") as stream:
        try:
            rc = subprocess.run(args, cwd=cwd, env=env, shell=False, stdout=stream,
                                stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, timeout=timeout).returncode
        except subprocess.TimeoutExpired:
            stream.write(f"\nCOMMAND TIMEOUT after {timeout}s\n".encode())
            timed_out = True
            rc = None
        except OSError as error:
            stream.write(str(error).encode())
            rc = None
    result = dict(step=name, argv=args, cwd=str(cwd), exit_code=rc, seconds=round(time.monotonic() - started, 3),
                  log=log.relative_to(folder.parent).as_posix(), sha256=digest(log))
    if timed_out:
        result["timed_out"] = True
    return result


def blind_counts(plan, rows):
    actual = [[r["trial"], r["repair"], r["manual"]] for r in rows]
    require(actual == plan and len(rows) == 7, "blind attempt omitted, duplicated or reordered")
    require([r["status"] for r in rows] == ["compile", "pass", "failed", "failed", "failed", "pass", "timeout"],
            "blind outcome changed")
    counts = dict(rounds=len(rows), autonomous=sum(r["status"] == "pass" and not r["manual"] for r in rows),
                  assisted=sum(r["status"] == "pass" and r["manual"] for r in rows),
                  unfinished=sum(r["status"] != "pass" for r in rows))
    require(counts == dict(rounds=7, autonomous=1, assisted=1, unfinished=5), "blind denominator changed")
    return counts


def batch_gate(expected, results, revision, batch_id, out=None, *, evidence_files=None, invalid=None):
    require(expected and len(results) == len(set(expected)) == len(expected)
            and {r["name"] for r in results} == set(expected),
            "missing or duplicate batch entry")
    require(nonblank(revision) and all(r["revision"] == revision for r in results), "mixed revisions")
    require(nonblank(batch_id) and all(r.get("batch_id") == batch_id for r in results), "mixed batches")
    if out is not None:
        plan = read(out / "plan.json")
        require(plan.get("revision") == revision and plan.get("batch_id") == batch_id
                and plan.get("expected") == list(expected), "changed batch plan")
    for field in ("artifact_sha256", "web_artifact_sha256"):
        values = [r[field] for r in results if field in r]
        if values:
            require(len(values) == len(results) and len(set(values)) == 1
                    and re.fullmatch("[0-9a-f]{64}", values[0]), f"mixed {field}")
    if out is not None:
        # Visit every row even if an earlier result failed. Keep the archive inventory complete.
        failed = [r["name"] for r in results if not verify_evidence(out / r["name"], r, evidence_files)]
        if invalid is not None:
            invalid.extend(failed)
        if failed:
            return False
    for row in results:
        commands = row["commands"]
        if (row["status"] != "pass" or not commands
                or any(c.get("exit_code") != 0 or c.get("timed_out") or c.get("skipped") for c in commands)):
            return False
        metrics = row.get("metrics", {})
        if not metrics:
            return False
        if row["name"] in PROFILES:
            if tuple(c.get("step") for c in commands) != ROOT_STEPS or (
                    metrics.get("ctest", {}).get("tests") != sorted(
                        runpy.run_path(str(ROOT / "ci/check_ctest.py"))["expected_tests"]())):
                return False
        elif len(commands) != 1:
            return False
        if row["name"] in ("scripts", "aggregator", "perf_gate") and metrics.get("tests_run", 0) <= 0:
            return False
        if row["name"] == "web_host" and not metrics.get("delivery"):
            return False
    return True


def classify_outside_batch(path, registered_name=None, ci_tier=None):
    """Attribute every non-selected verifier script to a transparent governance category."""
    if registered_name:
        return (
            "covered_by_parent_suite",
            f"registered suite '{registered_name}' (tier={ci_tier}); executed in --tier {ci_tier}/all",
        )
    entry = OUTSIDE_BATCH_CLASSIFICATION.get(path)
    if entry is not None:
        category, rationale = entry
        require(category in OUTSIDE_BATCH_CATEGORIES and category != "uncategorized",
                f"invalid outside_batch category for {path}: {category}")
        return category, rationale
    return (
        "uncategorized",
        "unclassified verifier script; register in SUITES or OUTSIDE_BATCH_CLASSIFICATION",
    )


def suite_inventory(frozen, active, results, tier="all"):
    """Index verifier entry points only. Historical documents never award a pass."""
    require(tier in TIER_CHOICES, f"unknown CI tier {tier}")
    paths = {path for path in frozen if re.fullmatch(r"(?:[^/]+/)*verify(?:_\w+)?\.py", path)}
    paths.discard("tests/final-review/verify.py")
    require(len(active) == len(set(active.values())), "duplicate verifier script")
    selected = {path: name for name, path in active.items()}
    registered = {path: name for name, path in SUITES.items()}
    outcomes = {row["name"]: row["status"] for row in results}
    rows = []
    for path in sorted(paths | selected.keys()):
        name = selected.get(path)
        reg_name = registered.get(path)
        ci_tier = SUITE_TIERS.get(reg_name) if reg_name else ("extra" if name else "outside_batch")
        doc = path.rpartition("/")[0] + "/evidence.md"
        state = "missing_script" if path not in paths else (
            outcomes.get(name, "not_run") if name else "outside_batch")
        if state == "outside_batch":
            outside_category, outside_rationale = classify_outside_batch(path, reg_name, ci_tier)
        else:
            outside_category, outside_rationale = None, None
        rows.append(dict(script=path, sha256=frozen.get(path), name=name, registered_name=reg_name,
                         ci_tier=ci_tier, state=state,
                         outside_category=outside_category, outside_rationale=outside_rationale,
                         history=doc if doc in frozen else None, history_sha256=frozen.get(doc)))
    counts = {state: sum(row["state"] == state for row in rows)
              for state in ("pass", "fail", "not_run", "outside_batch", "missing_script")}
    tier_counts = {t: sum(row["ci_tier"] == t for row in rows)
                   for t in (*CI_TIERS, "extra", "outside_batch")}
    outside_batch_counts = {cat: sum(row["outside_category"] == cat for row in rows)
                            for cat in OUTSIDE_BATCH_CATEGORIES}
    unregistered_outside_counts = {
        cat: sum(row["ci_tier"] == "outside_batch" and row["outside_category"] == cat for row in rows)
        for cat in OUTSIDE_BATCH_CATEGORIES
    }
    uncategorized_scripts = sorted(row["script"] for row in rows if row["outside_category"] == "uncategorized")
    selected_by_tier = {t: sorted(row["name"] for row in rows if row["name"] and row["ci_tier"] == t)
                        for t in (*CI_TIERS, "extra")}
    required = {n: rel for n, rel in SUITES.items() if tier_includes(tier, SUITE_TIERS[n])}
    missing = sorted(n for n, rel in required.items() if active.get(n) != rel or rel not in paths)
    missing_registered = sorted(set(registered) - paths)
    return dict(required=len(required), missing_required=missing, missing_registered=missing_registered,
                scope="verify.py and verify_*.py, excluding this aggregator", tier=tier,
                counts=counts, tier_counts=tier_counts,
                outside_batch_counts=outside_batch_counts,
                unregistered_outside_counts=unregistered_outside_counts,
                uncategorized=len(uncategorized_scripts),
                uncategorized_scripts=uncategorized_scripts,
                selected_by_tier=selected_by_tier,
                selected=len(active), discovered=len(paths), rows=rows,
                complete=bool(rows) and counts["pass"] == len(rows))


# Web targets and requirements from PRODUCTION_VALIDATION and
# PERFORMANCE_BUDGET. Prior research thresholds remain in the archive.
WEB_HOSTS = ("Desktop browser", "Physical mobile browser")
WEB_METRICS = {
    "interaction and recovery": "WebGL2, Chinese input, first click, rotation, lifecycle, context loss, A-B-A",
    "local cold start": "20 independent starts, cold and warm caches, visible feedback, all tails",
    "resident memory": "30 s idle, full game restart and swap peaks, process/WASM/GPU attribution",
    "presentation and input": "actual display timestamps, CPU submission, missed frames and backlog",
    "thermal stability": "at least 30 min, resource slope, temperature and throttling",
}
PRODUCT_REQUIREMENTS = {
    "independent game delivery": "Signed Web builds, script and UI behavior, rollback and replay parity",
    "simulation and visual regression": "Fixed-step parity, deterministic input and rendered frame comparisons",
    "WASM and first screen": "Complete Web artifact, Brotli q11 lgwin22, approved browser budgets",
    "batching and shader budgets": "Matched workload, actual draw calls, shader variants and build measurements",
    "independent authors and blind repair": "Independent projects and full blind trial denominator",
    "compatibility and recovery": "Upgrade, failed update and whole-package rollback",
    "release review": "Signed Web artifact, licenses, Probe stripping and independent approval",
}


def hardware_gaps():
    return [dict(host=host, metric=metric, target=target, measured=None, delta=None, status=MISSING)
            for host in WEB_HOSTS for metric, target in WEB_METRICS.items()]


def unittest_metrics(log):
    counts = re.findall(r"^Ran (\d+) tests? in [\d.]+s\s*$", log, re.MULTILINE)
    require(len(counts) == 1 and int(counts[0]) > 0 and log.strip().endswith("\nOK"),
            "missing, empty, skipped or failed unittest run")
    return dict(tests_run=int(counts[0]), output=log)


def web_delivery(log):
    marker = "PASS WEB_HOST runtime-2d backend=WebGL2 lifecycle=ok input=ok shutdown=ok ime=ok"
    records = [line for line in log.splitlines() if line.startswith("PASS WEB_HOST ")]
    require(records == [marker], "expected one compiled Chrome lifecycle, input, shutdown and IME trace")
    return dict(delivery="compiled Chrome Runtime2D host", trace=log)



WINDOW_PROFILES = {"wasm": "none", "wasm_asan": "address", "wasm_ubsan": "undefined"}
WINDOW_CASES = tuple(f"PASS WSTACK-{i:02} " for i in range(1, 26))


def window_metrics(data, log):
    suites = f"{len(WINDOW_CASES)}/{len(WINDOW_CASES)}"
    targets = data.get("targets", {})
    require(data.get("crossTargetParity") is True and set(targets) == set(WINDOW_PROFILES),
            "ui_window_stack requires exactly WASM Release, ASan and UBSan")

    def deterministic_lines(lines):
        return [line for line in lines if not line.startswith("PERF_METRIC ")]

    base_lines = targets["wasm"].get("outputLines", [])
    require(isinstance(base_lines, list), "ui_window_stack wasm outputLines must be a list")
    base_det = deterministic_lines(base_lines)

    for name, sanitizer in WINDOW_PROFILES.items():
        row = targets[name]
        lines = row.get("outputLines", [])
        perf = row.get("perfMetrics")
        require(row.get("sanitizer") == sanitizer and row.get("suites") == suites
                and type(row.get("checks")) is int and row.get("checks", 0) > 0
                and row.get("failures") == row.get("leaks") == 0
                and row.get("allocs") == row.get("deallocs") and row.get("allocs", 0) > 0
                and min(row.get(k, 0) for k in ("binaryBytes", "mapBytes", "rmluiSymbolLines")) > 0
                and type(row.get("stackBytes")) is int and row.get("stackBytes") == 65536
                and isinstance(perf, dict)
                and type(perf.get("stack_bytes")) is int and perf.get("stack_bytes") == 65536
                and re.fullmatch("[0-9a-f]{16}", row.get("overallFingerprint", "")),
                f"ui_window_stack {name} missing checks, 64 KiB stack, symbols or clean allocation result")
        summary = (f"suites={suites} checks={row['checks']} failures=0 allocs={row['allocs']}/{row['deallocs']} "
                   f"leaks=0 overall_fp={row['overallFingerprint']}")
        require(isinstance(lines, list), f"ui_window_stack {name} outputLines must be a list")
        perf_lines = [line for line in lines if line.startswith("PERF_METRIC ")]
        det_lines = deterministic_lines(lines)
        require(len(perf_lines) == 1 and "stack_bytes=65536" in perf_lines[0].split()
                and det_lines == base_det
                and len(det_lines) == len(WINDOW_CASES) + 1
                and all(line.startswith(prefix) for line, prefix in zip(det_lines, WINDOW_CASES))
                and det_lines[-1] == f"UI_WINDOW_STACK_TESTS {summary}"
                and f"ALL CHECKS PASSED: targets=3(wasm,wasm_asan,wasm_ubsan) {summary} parity=100%" in log.splitlines(),
                f"ui_window_stack {name} output, 64 KiB stack or fingerprint mismatch")
    return data


def check_compat_targets(data):
    targets = data.get("targets", {})
    require(set(targets) == {"wasm32_release", "wasm32_asan", "wasm32_ubsan"},
            "invalid compatibility profiles")
    summary = targets["wasm32_release"].get("summary", {})
    require(summary.get("cases", 0) > 0 and summary.get("checks", 0) > 0
            and summary.get("failures") == summary.get("failed_cases") == 0
            and all(r.get("exit") == 0 and r.get("summary") == summary for r in targets.values()),
            "missing or inconsistent compatibility checks")


def suite_metrics(name, folder, track=Path, *, extra_script=None):
    def read_report(path):
        return read(track(path))

    log = track(folder / "run.log").read_text(encoding="utf-8", errors="replace")
    run_dir = folder / "run" if name in SUBDIR_SUITES else folder
    if name == "blind":
        plan = read_report(folder / "plan.json")["rounds"]
        inputs = {}
        require({p.name for p in folder.glob("*_rounds")} == {"wasm_rounds", "vm_rounds"},
                "blind replay profiles mismatch")
        for abi in ("wasm", "vm"):
            rows = read_report(folder / f"{abi}_rounds/rounds.json")
            counts = blind_counts(plan, rows)
            inputs[abi] = dict(rows=rows, summary=read_report(folder / f"{abi}_rounds/summary.json"))
        return dict(denominator=counts, replays=inputs, source="offline replay")
    if name in ("scripts", "aggregator", "perf_gate"):
        return unittest_metrics(log)
    if name == "web_host":
        report = read_report(run_dir / "verification.json")
        checks = report["checks"]
        require(report.get("passed") is True and len(checks) == 1 and checks[0].get("buildId")
                and checks[0].get("compiled") is True and checks[0].get("browserExecuted") is True
                and checks[0].get("physicalDeviceExecuted") is False
                and checks[0].get("trace") == dict(
                    lifecycle="ok", input="ok", ime="ok", surface="ok", identity="ok", shutdown="ok"),
                "incomplete compiled browser evidence")
        return dict(**web_delivery(log), checks=checks)
    if name == "docs":
        require(re.search(r"OK [1-9]\d* documents", log), "missing docs results")
        return dict(output=log)
    if name == "reload_dascript":
        data = read_report(run_dir / "summary.json")
        require(data.get("deterministic") is True and set(data["targets"]) == {"wasm"} and data["version"] == "0.6.6"
                and data["revision"] == "886801f9d006a878deb83de86f73f02545459338",
                "real daScript reload parity or revision mismatch")
        return data
    if name == "android":
        data = read_report(run_dir / "verification.json")
        host = data.get("host", {})
        require(data["build_and_host"] == "pass" and data["apk"]["bytes"] > 0
                and host.get("target") == "wasm32-node" and host.get("replay_equal") == 140
                and host.get("late_first_difference") == ["1", "10"]
                and data["apk"]["signature"] and data["apk"]["rejected"],
                "android apk or host verification failure")
        return data
    if name == "c41_swap":
        data = read_report(run_dir / "summary.json")
        validate_c41(data)
        return data
    if name in ("rhi_gles3", "vulkan_android"):
        from android_ndk import ndk_metrics
        return ndk_metrics(name, run_dir, log, track)
    if name == "device":
        data = read_report(run_dir / "device_report.json")
        replay = data.get("web_result", {}).get("replay", {})
        trace = replay.get("trace", [])
        require(data["failed"] == 0 and data["passed"] >= 13 and replay.get("rc") == 0
                and len(trace) == 140 and data.get("headless_fp")
                and data["headless_fp"] == replay.get("fingerprint") == trace[-1],
                "device WebGL2 checks failed")
        require(data["performanceStatus"] == "blocked" and data["performance"]["sampleStatus"] == "complete",
                "device sample missing or presentation overclaimed")
        return data
    if name == "final_device":
        data = read_report(run_dir / "final_device_report.json")
        profile = data.get("final01_profiles", {}).get("core_probe_webgl2", {})
        require(data["failed"] == 0 and data["passed"] >= 6 and data.get("final02_bundle_swap_exit") == 0
                and profile.get("raw_bytes", 0) > 0 and profile.get("gzip_bytes", 0) > 0
                and re.fullmatch(r"[0-9a-f]{16}", data.get("final03_endurance", {}).get("replayFp", "")),
                "final-device WebGL2 endurance checks failed")
        require(data["performanceStatus"] == "blocked" and data["performance"]["sampleStatus"] == "complete",
                "final-device sample missing or presentation overclaimed")
        return data
    if name == "ui":
        data = read_report(run_dir / "verify_report.json")
        wasm = data.get("targets", {}).get("wasm", {})
        require(set(data["targets"]) == {"wasm"} and wasm.get("passedUnits") == 18 and wasm.get("failures") == 0
                and wasm.get("binaryBytes", 0) > 0 and wasm.get("mapBytes", 0) > 0
                and "NOVA_UI_TESTS passed_units=18/18 failures=0" in log,
                "ui WASM fixture or symbol-map checks failed")
        return data
    if name == "e2e_script_ui":
        data = read_report(run_dir / "summary.json")
        require(data.get("deterministic") is True and data.get("leaks") == 0
                and set(data.get("targets", {})) == {"wasm"}
                and all(data["targets"]["wasm"].get(k) == data[k] for k in ("checks", "overallHash", "leaks"))
                and int(data.get("checks", 0)) > 0 and bool(data.get("overallHash"))
                and "PASS tests/e2e_script_ui" in log,
                "e2e_script_ui parity or leak check failed")
        return data
    if name == "entity_handle_compat":
        data = read_report(run_dir / "summary.json")
        outputs = data.get("outputs", {})
        require(set(outputs) == {"live_bridge", "compat_core", "scene_interop", "reflection_interop"}
                and all(v.get("deterministic") is True and v.get("wasm32") for v in outputs.values())
                and data.get("failed") == 0 and data.get("passed") == data.get("total")
                and int(data.get("total", 0)) > 0 and "RESULT: PASS" in log,
                "entity_handle_compat checks failed")
        return data
    if name == "abi_compat":
        data = read_report(run_dir / "verification_summary.json")
        check_compat_targets(data)
        require(data.get("result") == "PASS" and data.get("check_docs_exit") == 0
                and data.get("scripts_unittests_exit") == 0,
                "abi_compat C99 compatibility checks failed")
        return data
    if name in ("render2d_gpu", "dascript_aot", "check01_batcher_gpu", "probe08_gpu"):
        from gpu_metrics import gpu_metrics
        return gpu_metrics(name, run_dir, log, track)
    if name == "wasm_budget_2d":
        data = read_report(run_dir / "summary.json")
        perf = runpy.run_path(str(ROOT / "ci/perf_regression_gate.py"))
        perf["extract_wasm_budget_2d"](data)
        sizes = data["sizes"]
        ta, tb = sizes["tier_a"], sizes["tier_b"]
        require(data.get("ok") is True and ta.get("withinBudget") is True and tb.get("withinBudget") is True
                and all(0 < int(m["wasm"]["brotliBytes"]) <= int(m["firstLoadBrotliBytes"]) <= 1200000
                        for m in (ta, tb))
                and all(m["totalHits"] == 0 for m in data["linkerMaps"].values())
                and "PASS P0_5_WASM_BUDGET_2D" in log, "wasm_budget_2d <=1.2MB Brotli budget failed")
        return data
    if name == "ui_window_stack":
        return window_metrics(read_report(run_dir / "verify_report.json"), log)
    if name == "runtime_2d":
        data = read_report(run_dir / "verify_report.json")
        validate = runpy.run_path(str(ROOT / "ci/verify_clean_build.py"))["validate_runtime2d_report"]
        ok, errors = validate(data, log)
        require(ok, f"runtime_2d verification failed: {errors}")
        return data
    if name == "sust03_compat_migration":
        data = read_report(run_dir / "verification_summary.json")
        check_compat_targets(data)
        require(data["targets"]["wasm32_release"]["summary"]["cases"] == 4
                and data.get("abi_compat_regression_exit") == 0
                and data.get("result") == "PASS" and not data.get("failures")
                and int(data.get("checks_total", 0)) > 0
                and data.get("checks_passed") == data.get("checks_total")
                and data.get("check_docs_exit") == 0
                and data.get("scripts_unittests_exit") == 0
                and "RESULT PASS" in log,
                "sust03_compat_migration plugin reload or REC-10 migration check failed")
        return data
    if name in INDUSTRIAL_SUITES:
        from industrial_metrics import industrial_metrics
        return industrial_metrics(name, run_dir, log, track)
    if name not in SUITES:
        from extra_metrics import extra_metrics
        return extra_metrics(extra_script, folder, track)
    verified = name in ("rhi", "reload", "bundle")
    data = read_report(folder / ("verification_summary.json" if verified else "summary.json"))
    if verified:
        require(data["result"] == "PASS" and not data["failures"]
                and (name == "rhi" or data.get("checks_total", 0) > 0
                     and data["checks_passed"] == data["checks_total"]),
                "suite reported failures or no checks")
    if name == "reload":
        require(set(data["test_summary"]) == {"wasm"}, "reload target mismatch")
    if name == "rhi":
        data["golden"] = read_report(folder / "artifacts/diff_report.json")
        require(data.get("check_docs_exit") == data.get("scripts_unittest_exit") == 0
                and set(data["conf04"]["stress"]) == {"null", "webgl2"}, "missing backend")
        require(data["golden"]["comparisons"] and all(c["passed"] for c in data["golden"]["comparisons"]),
                "missing or failed golden comparison")
    elif name == "runtime":
        for mode in ("undefined", "address"):
            probe = data["fuzz01"]["emscripten_wasm32"][mode]
            require(probe["status"] == "LIVE" and probe["defect_exit_code"] and probe["clean_exit_code"] == 0,
                    f"{mode} detector not live")
        full = {"wasm", "wasm_address", "wasm_undefined"}
        require(set(data["fuzz02"]["seeds"]) == {"primary", "secondary"}
                and set(data["fuzz03"]) == set(data["fuzz02"]["reducer"]["replays"]) == full,
                "fuzz profile mismatch")
        for seed in ("primary", "secondary"):
            rows = data["fuzz02"]["seeds"][seed]
            required = full if seed == "primary" else {"wasm"}
            require(required == rows.keys() and all(int(r["ops"]) == 52000 and int(r["stale_rej"]) > 0
                    for r in rows.values()), "missing fuzz row or stale handle rejection")
    elif name == "fuzz04":
        data["recovery"] = {}
        require(set(data["archives"]) == set(data["median_us"]) == {"wasm"}, "unexpected fuzz04 profile")
        lines = track(folder / "wasm/recovery.log").read_text(encoding="utf-8").splitlines()
        data["recovery"]["wasm"] = [line for line in lines if line.startswith("RECOVER ")]
        require("RECOVER reload tick=9 bindings=2 signals=1 unchanged=1" in lines, "bad reload mutated state")
    elif name == "diagnostics":
        require("shipping 0 DebugDraw symbols" in log and set(data["bench_summary"]) == {"wasm_development", "wasm_shipping"}
                and data["profiles"] == ["DEBUG", "DEVELOPMENT", "SHIPPING"]
                and all(set(data["deterministic_results"][p]) == {"wasm"} for p in data["profiles"]), "DIAG evidence")
    elif name == "export":
        c = data["releaseChecklistSummary"]
        require(data["status"] == "PASS" and
                data["exportedTargets"] == ["web", "macos", "ios", "windows", "android", "headless"] and
                data["signedTemplates"] == ["web/WebGL2", "macos/Metal", "ios/Metal", "windows/D3D12",
                                            "android/Vulkan", "android/GLES3", "headless/None"] and
                c == dict(approvedCount=0, blockedCount=1, targetCount=8, uncertifiedCount=7),
                "release denominator")
    return data


def build_inventory(folder, name, track=Path):
    require(name in PROFILES, f"unexpected build profile {name}")
    cache = track(folder / "CMakeCache.txt").read_text(encoding="utf-8").splitlines()
    for key in ("NOVA_BUILD_HEADLESS", "NOVA_BUILD_RENDERING", "BUILD_TESTING",
                *(f"NOVA_BUILD_{opt}_TESTS" for opt in TEST_OPTIONS)):
        require(any(line in (f"{key}:BOOL=ON", f"{key}:UNINITIALIZED=ON") for line in cache),
                f"{key} not applied")
    files = {}
    for p in sorted(folder.rglob("*")):
        if not p.is_file() or p.suffix.lower() not in (".a", ".lib", ".dll", ".exe", ".js", ".wasm"):
            continue
        rel = p.relative_to(folder)
        if "CMakeFiles" in rel.parts and p.suffix not in (".a", ".lib", ".dll"):
            continue
        require(p.suffix.lower() not in (".exe", ".lib", ".dll") and p.stat().st_size > 0,
                f"unexpected native or empty build output: {rel}")
        files[rel.as_posix()] = dict(bytes=p.stat().st_size, sha256=digest(track(p)))
    groups = {}
    for ext in (".a", ".wasm", ".js"):
        sizes = [v["bytes"] for k, v in files.items() if k.endswith(ext)]
        groups[ext] = dict(count=len(sizes), bytes=sum(sizes))
    libs = [k for k in files if k.endswith((".a", ".lib", ".dll"))]
    missing = REQUIRED_LIBS - {Path(k).name for k in libs}
    require(not missing, f"missing 2D libraries: {sorted(missing)}")
    require(groups[".wasm"]["count"], "no linked outputs")
    return dict(files=files, groups=groups, configuration=name)


def profile_commands(name, src, folder, em):
    require(name in PROFILES, "unknown build profile")
    flags = ["-DCMAKE_TOOLCHAIN_FILE=" + (em / "cmake/Modules/Platform/Emscripten.cmake").as_posix(),
             "-DCMAKE_CROSSCOMPILING_EMULATOR=node"]
    check = [*PY, src / "ci/check_ctest.py", folder, "--wasm"]
    report = folder / "ctest.xml"
    return [
        ("configure", ["cmake", "-S", src, "-B", folder, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                       "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", "-DNOVA_BUILD_HEADLESS=ON",
                       "-DNOVA_BUILD_RENDERING=ON", "-DBUILD_TESTING=ON",
                       *(f"-DNOVA_BUILD_{module}_TESTS=ON" for module in TEST_OPTIONS), *flags]),
        ("build", ["cmake", "--build", folder, "--parallel", "4"]),
        ("discover", check),
        ("ctest", ["ctest", "--test-dir", folder, "--no-tests=error", "--output-on-failure",
                   "--output-junit", report]),
        ("validate", [*check, "--junit", report]),
    ]


def ctest_metrics(src, folder, name):
    report = folder / "ctest.xml"
    checker = runpy.run_path(str(src / "ci/check_ctest.py"))
    xml = ET.parse(report).getroot()
    checker["check_results"](xml, wasm=name == "wasm-2d")
    names = sorted(c.attrib["name"] for c in xml.findall(".//testcase"))
    require(names, "no CTest execution evidence")
    return dict(tests=names, junit=report.relative_to(folder.parent).as_posix(), sha256=digest(report))


def verify_evidence(folder, row, evidence_files=None):
    """Recompute metrics using only the item's files. Record paths as actually consumed."""
    def track(path):
        rel = path.relative_to(folder.parent).as_posix()
        require(path.resolve() == folder.parent.resolve() / rel, f"redirected evidence: {rel}")
        if evidence_files is not None and rel not in evidence_files:
            evidence_files[rel] = digest(path)
        return path

    try:
        name = row["name"]
        if folder.name != name or read(track(folder / "audit.json")) != row:
            return False
        for c in row["commands"]:
            if c["step"] not in (ROOT_STEPS if name in PROFILES else ("run",)):
                return False
            path = track(folder / (c["step"] + ".log"))
            if Path(c["log"]) not in (path.relative_to(folder.parent), path) or digest(path) != c["sha256"]:
                return False
        if name in PROFILES:
            report = track(folder / "ctest.xml")
            metrics = build_inventory(folder, name, track)
            metrics["ctest"] = ctest_metrics(ROOT, folder, name)
            if row["metrics"]["ctest"]["junit"] == str(report):
                metrics["ctest"]["junit"] = str(report)  # Legacy in-place batch.
        else:
            if name in ("wasm_budget_2d", "check02_asset_evict"):
                if digest(track(folder / "run/summary.json")) != row["summary_sha256"]:
                    return False
            if name not in GATES and name not in SUITES:
                script = row["extra_script"]
                argv = row["commands"][0]["argv"]
                require(Path(argv[-3]).as_posix().endswith("/" + script)
                        and argv[-2] == "--output" and Path(argv[-1]).name == name,
                        "extra verifier identity mismatch")
                metrics = suite_metrics(name, folder, track, extra_script=script)
            else:
                metrics = suite_metrics(name, folder, track)
            if name == "wasm_budget_2d":
                check_budget_lock(folder.parent, row["commands"][0], metrics)
        return metrics == row["metrics"]
    except (OSError, KeyError, TypeError, ValueError, IndexError, AttributeError, ET.ParseError):
        return False


def execute(name, src, out, revision, batch_id, base, em, suites=None):
    active = SUITES if suites is None else suites
    folder = out / name
    folder.mkdir()
    env = dict(base, TEMP=str(folder), TMP=str(folder), TMPDIR=str(folder))
    row = dict(name=name, revision=revision, batch_id=batch_id, commands=[], status="fail")
    print("START", name, flush=True)
    try:
        if name in active and name not in SUITES:
            row["extra_script"] = active[name]
        if name in WASM_SUITES or row.get("extra_script") in {
                "tests/vfx_stress/verify.py", "tests/stress_hot_reload/verify.py", "tests/stress_multiworld/verify.py"}:
            cache = out / "cache" / name
            seed_cache = Path(env["NOVA_EM_CACHE_SEED"]) if env.get("NOVA_EM_CACHE_SEED") else (em / "cache")
            if seed_cache.is_dir():
                shutil.copytree(seed_cache, cache, ignore=shutil.ignore_patterns("build", "*.lock"))
            else:
                cache.mkdir(parents=True, exist_ok=True)
            env["EM_CACHE"] = str(cache)
            env.pop("EM_FROZEN_CACHE", None)
        if name in PROFILES:
            commands = profile_commands(name, src, folder, em)
        elif name in GATES:
            commands = [("run", GATES[name])]
        else:
            target_out = folder / "run" if name in SUBDIR_SUITES else folder
            chrome = env.get("NOVA_CHROME") or "C:/Program Files/Google/Chrome/Application/chrome.exe"
            args = ["--out", target_out] if name == "runtime_2d" else ["--output", target_out]
            if name == "web_host":
                args = ["--compiled", "--chrome", chrome, "--output", target_out]
            if name == "wasm_budget_2d" and env.get("NOVA_VENDOR_LOCK"):
                args.extend(["--vendor-lock", env["NOVA_VENDOR_LOCK"]])
            entry = src / active[name]
            if name in ("rhi_gles3", "vulkan_android"):
                entry = src / "tests/final-review/android_ndk.py"
                args = ["--suite", name, *args]
            commands = [("run", [*PY, entry, *args])]
        for step, argv in commands:
            result = command(folder, step, argv, src if name in GATES else folder, env)
            row["commands"].append(result)
            require(result["exit_code"] == 0, f"{step} exit={result['exit_code']}, see {result['log']}")
        if "extra_script" in row:
            row["metrics"] = suite_metrics(name, folder, extra_script=row["extra_script"])
        else:
            row["metrics"] = build_inventory(folder, name) if name in PROFILES else suite_metrics(name, folder)
        if name in PROFILES:
            row["metrics"]["ctest"] = ctest_metrics(src, folder, name)
        if name in ("wasm_budget_2d", "check02_asset_evict"):
            row["summary_sha256"] = digest(folder / "run/summary.json")
        row["status"] = "pass"
    except Exception as error:
        row["error"] = f"{type(error).__name__}: {error}"
    save(folder / "audit.json", row)
    print(name, row["status"], row.get("error", ""), flush=True)
    return row


def decompress_history(data):
    try:
        import brotli
    except ImportError as exc:
        raise ValueError("Brotli unavailable for historical verification") from exc
    try:
        return brotli.decompress(data)
    except brotli.error as exc:
        raise ValueError(f"invalid historical Brotli input: {exc}") from exc


def historical_modules(src):
    # Archived files are independent controls. Never sum them or substitute them for a shipped shell.
    controls = [
        ("common", "00/review-20261215/first", "m0",
         "cc214d7919832b1af0ea3c17848fc92a8249014f05c7e826cce19f109ab341a0"),
        ("script", "01/run-20261215", "script_interp",
         "48a67307562121c4b5593af5233241c5a5e70eea62b439e042d6543ebc88e57a"),
        ("script", "01/run-20261215", "script_nano",
         "6f8e2cd8901fe68e57a660be07c7952bdd5da550e7d163534cdc538bae256470"),
        ("ui", "02/run-20261215", "ui_probe",
         "2d6f69b2a6b4b536f39c20ff27449db22a36a9fed6f02178ecbf255e37ce98b6")]
    rows = []
    for probe, batch, stem, expected in controls:
        folder = TEMP / ("TASK-001-" + batch) / "wasm"
        evidence = f"probes/{probe}/evidence.md"
        row = dict(host="Windows x64 / Node wasm32", name=stem, evidence=evidence,
                   input=str(folder), status="unverified", compression="Brotli q11 lgwin22")
        try:
            for ext in (["wasm"] if stem == "m0" else ["wasm", "js"]):
                path = folder / f"nova_{stem}.{ext}"
                compressed = path.with_suffix(path.suffix + ".br")
                raw, br = path.read_bytes(), compressed.read_bytes()
                require(decompress_history(br) == raw, f"invalid Brotli pair {path}")
                if ext == "wasm":
                    require(sha256(raw).hexdigest() == expected, f"archived module drift {path}")
                row[ext] = dict(file=path.name, raw=len(raw), brotli=len(br),
                                sha256=sha256(raw).hexdigest(), br_sha256=sha256(br).hexdigest())
            amount = row["wasm"]["brotli"]
            doc = (src / evidence).read_text(encoding="utf-8")
            require(f"{amount:,} B" in doc, "archived evidence size mismatch")
            row.update(delta_bytes=amount - 1200000, status="over_reference" if amount > 1200000 else "partial_only")
        except (OSError, ValueError) as error:
            row["error"] = str(error)
        rows.append(row)
    return rows


def validate_c41(data, *, historical=False):
    v = data["validation"]
    sealed = (data["sealSha256"] in C41_HISTORICAL_SEALS if historical
              else data["sealSha256"] == C41_SWAP_SEAL)
    sizes = (5497916, 800885) if historical else (5497958, 803454)
    require(data["status"] == "PASS" and sealed and data["sealedByteIdenticalPrePost"] is True
            and (data["c41RawBytes"], data["c41BrotliBytes"]) == sizes, "C41 sealed shell mismatch")
    require(v["instances"] == v["pageLoadCount"] == 1 and v["requestCounts"]["C41.wasm"] == 1
            and v["requestCounts"]["A.nvprog"] == 2 and v["requestCounts"]["B.nvprog"] == 1
            and [row["rc"] for row in v["loadResults"]] == [0, -66, -60, -65, -67, 0, 0]
            and [row["label"] for row in v["loadResults"][-2:]] == ["swap_to_B", "swap_back_to_A"]
            and v["frameCount"] == len(data["frames"]) == 13 and v["touchCount"] == len(data["touches"]) == 3
            and all(v[key] == 0 for key in ("compilerEntryCount", "sourceReadCount", "glErrors",
                                           "uiLiveGeometries", "foundationLeaks")), "C41 swap trace incomplete")


def c41_evidence(combined, current, archive=TEMP / "c41_swap/summary.json"):
    # Separate later standalone evidence from the original C11/C21 experiment and from a fresh run.
    result = dict(history="unverified", current_batch="unverified", physical_wechat="unverified",
                  path=str(archive))
    if current:
        validate_c41(current)
        result["current_batch"] = "pass_chrome_only"
    try:
        result["sha256"] = digest(archive)
        require(result["sha256"] == "754c7c39d20893b497283a758927c132b779ca2094f6dfe8259431fc44481254",
                "standalone C41 historical summary changed")
        validate_c41(read(archive), historical=True)
        result["history"] = "pass_chrome_only"
    except (OSError, KeyError, TypeError, ValueError) as error:
        result["error"] = str(error)
    return result


def classify_combined_cell(cell, wasm_brotli, swap_b_verified):
    """Never conflate C41 under-budget restore size with C11 dynamic A->B->A swap."""
    delta = wasm_brotli - 1200000
    if cell == "C21":
        require(not swap_b_verified, "static Nano cell cannot claim dynamic B swap")
        return delta, "static_only"
    if delta > 0:
        return delta, "over_reference"
    if not swap_b_verified:
        return delta, "under_reference_swap_unverified"
    return delta, "within_reference_chrome_only"


def audit_combined_cold_start(cold):
    """Preserve every >1500 ms tail round; never hide slow starts behind medians."""
    n = int(cold["n"])
    completed = int(cold["completed"])
    under = int(cold["under1500"])
    max_ms = float(cold["process"]["max"])
    require(n == 20 and completed == 20 and 0 <= under <= n, "incomplete cold-start denominator")
    if under < n or max_ms >= 1500.0:
        return dict(completed=completed, under1500=under, max_ms=max_ms,
                    median_ms=float(cold["process"]["median"]),
                    p95_ms=float(cold["process"]["p95"]), status="over_reference_tail")
    return dict(completed=completed, under1500=under, max_ms=max_ms,
                median_ms=float(cold["process"]["median"]),
                p95_ms=float(cold["process"]["p95"]), status="within_reference_chrome_only")


def combined_shells(src, archive=COMBINED_DIR):
    """Cryptographically audit the sealed M0-WEBGL-COMBINED archive without rerunning 59 Chrome sessions."""
    out = dict(input=str(archive), physical_wechat="unverified", cells=[], cold_start={}, idle_rss={},
               swap={}, status="unverified")
    try:
        joined_seal_path = archive / "joined/seal.json"
        active_seal_path = archive / "active/seal.json"
        require(digest(joined_seal_path) == COMBINED_JOINED_SEAL, "joined/seal.json SHA-256 drift")
        require(digest(active_seal_path) == COMBINED_ACTIVE_SEAL, "active/seal.json SHA-256 drift")
        for rel, expected in COMBINED_REPORT_HASHES.items():
            require(digest(archive / rel) == expected, f"{rel} SHA-256 drift")
        out["report_sha256"] = COMBINED_REPORT_HASHES
        seal = read(joined_seal_path)
        active_files = read(active_seal_path)["files"]
        require(len(active_files) == 14 and all(
            digest(archive / "active/shell" / name) == expected for name, expected in active_files.items()),
            "active shell drift")
        require(all(active_files[name] == seal["files"][name] for name in ("C41.wasm", "C41.js")),
                "C41 differs across active and joined seals")
        pkgs = read(archive / "cost/packages.json")["table"]
        cost = read(archive / "cost/summary.json")
        swap = read(archive / "swap-2/swap.json")
        require(cost.get("physicalWechat") == "unverified", "unexpected physicalWechat status")
        require(swap["C11"]["instances"] == 1 and swap["C11"]["leaks"] == 0 and not swap["C11"]["errors"]
                and swap["C11"]["frames"] == 34 and -66 in swap["C11"]["loads"]
                and -65 in swap["C11"]["loads"] and -11 in swap["C11"]["loads"],
                "C11 A->B->A swap archive verification failed")
        require(swap["C21"]["leaks"] == 0 and not swap["C21"]["errors"] and -30 in swap["C21"]["loads"],
                "C21 static rejection archive verification failed")
        out["joined_seal_sha256"] = COMBINED_JOINED_SEAL
        out["active_seal_sha256"] = COMBINED_ACTIVE_SEAL
        out["swap"] = dict(C11_dynamic_a_b_a="pass_chrome_only", C21_static_reject="pass_chrome_only",
                           C41_dynamic_b_swap="unverified")
        combined_doc = (src / "probes/combined/evidence.md").read_text(encoding="utf-8")
        cost_doc = (src / "probes/cost/evidence.md").read_text(encoding="utf-8")
        br_dir = archive / "brotli-q11-w22-1.2.0"
        for cell, role, swap_b in (
            ("C11", "full interpreter + RmlUi + WebGL2", True),
            ("C21", "Nano static + RmlUi + WebGL2", False),
            ("C31", "full lib restore + RmlUi + WebGL2", False),
            ("C41", "NoFusion-Oz restore + RmlUi + WebGL2", False),
        ):
            row = dict(cell=cell, role=role, swap_b_verified=swap_b,
                       host="Windows x64 / Chrome 158 WebGL2", compression="Brotli q11 lgwin22")
            for ext in ("wasm", "js"):
                fname = f"{cell}.{ext}"
                expected_sha = seal["files"][fname]
                raw = (archive / "joined/shell" / fname).read_bytes()
                actual_sha = sha256(raw).hexdigest()
                require(actual_sha == expected_sha, f"combined shell drift {fname}")
                br = (br_dir / actual_sha).read_bytes()
                require(decompress_history(br) == raw, f"invalid Brotli pair {fname}")
                row[ext] = dict(file=fname, raw=len(raw), brotli=len(br),
                                sha256=actual_sha, br_sha256=sha256(br).hexdigest())
            wasm_br = row["wasm"]["brotli"]
            js_br = row["js"]["brotli"]
            pkg = pkgs[cell]
            require(pkg["wasm"] == wasm_br and pkg["glue"] == js_br, f"packages.json mismatch for {cell}")
            require(str(wasm_br) in combined_doc and str(wasm_br) in cost_doc,
                    f"combined/cost evidence size mismatch for {cell}")
            delta, status = classify_combined_cell(cell, wasm_br, swap_b)
            row.update(first_screen_brotli=pkg["initial"], delta_bytes=delta, status=status)
            out["cells"].append(row)
        for cell in ("C11", "C41"):
            variant = cost["variants"][cell]
            out["cold_start"][cell] = audit_combined_cold_start(variant["cold"])
            idle_rss = variant["idle"]["rss"]
            out["idle_rss"][cell] = dict(delta_bytes=int(idle_rss["delta"]),
                                         delta_vs_40mb=int(idle_rss["delta"]) - 40000000,
                                         scope="Chrome process tree RSS, not physical WeChat private RSS")
        out["status"] = "verified_with_gaps"
    except (OSError, KeyError, ValueError) as error:
        out["error"] = str(error)
    return out


def ci_inventory(src, tier):
    """Validate the local contracts, including unselected tiers, without running suites."""
    required = ["ci/check_ctest.py", "ci/verify_clean_build.py", "ci/perf_regression_gate.py",
                "ci/perf_baseline.json", "scripts/check_docs.py", "scripts/test_publish_recovery.py",
                "scripts/wasm_link_map.py", "scripts/test_shader_runtime_map.py",
                "ci/test_check_ctest.py", "ci/test_verify_clean_build.py", "ci/test_perf_regression_gate.py",
                "tests/final-review/test_final_review.py", *SUITES.values()]
    errors = [f"missing {name}" for name in required if not (src / name).is_file()]
    if errors:
        return dict(ok=False, errors=errors, selected=[], ctest={}, performance={},
                    runtime2d_suites=None, window_profiles=WINDOW_PROFILES)
    expected = runpy.run_path(str(src / "ci/check_ctest.py"))["expected_tests"]()
    clean = runpy.run_path(str(src / "ci/verify_clean_build.py"))
    perf = runpy.run_path(str(src / "ci/perf_regression_gate.py"))
    wstack = runpy.run_path(str(src / "tests/ui_window_stack/verify.py"))
    try:
        perf["load_baseline"]()
    except (ValueError, OSError, KeyError) as exc:
        errors.append(f"performance baseline: {exc}")
    metrics = {k: sorted(v) for k, v in perf["REQUIRED_METRICS"].items()}
    for module in ("android_ndk", "industrial_metrics", "gpu_metrics"):
        if not (src / f"tests/final-review/{module}.py").is_file():
            errors.append(f"missing validator: {module}")
    scheduled = [n for group in PARALLEL_GROUPS for n in group] + list(SERIAL_SUITES)
    if sorted(scheduled) != sorted((*SUITES, *PROFILES)) or len(set(SUITES.values())) != len(SUITES):
        errors.append("missing or duplicate scheduled entry")
    if (set(GATE_TIERS) != set(GATES) or set(GATE_TIERS.values()) != {"pr"}
            or PROFILE_TIERS != {"wasm-2d": "pr"}
            or set(SUITE_TIERS) != set(SUITES) or set(GATES) != {"docs", "scripts", "aggregator", "perf_gate"}
            or PROFILES != ("wasm-2d",)
            or [sum(tier_includes(t, x) for x in SUITE_TIERS.values()) for t in CI_TIERS] != [4, 35, 41]
            or set(GATES) & set(SUITES) or set(GATES) & set(PROFILES)
            or not all(GATES.values())):
        errors.append("unexpected gate, profile or suite denominator")
    if (clean["EXPECTED_CTEST_COUNTS"] != {"wasm-2d": 30}
            or clean["RUNTIME2D_SUITES"] != 28
            or WINDOW_PROFILES != {"wasm": "none", "wasm_asan": "address", "wasm_ubsan": "undefined"}
            or WINDOW_CASES != tuple(f"PASS {case} " for case in wstack["EXPECTED_SUITES"])
            or set(clean["MODULE_TEST_OPTIONS"]) != set(TEST_OPTIONS)
            or sorted(expected.values()) != ["purity"] * 11 + ["unit"] * 19
            or {k: len(v) for k, v in metrics.items()} != {"wasm_budget_2d": 6, "check02_asset_evict": 8}):
        errors.append("unexpected clean build, CTest or performance denominator")
    plan = tier_plan(tier, resolve_active_suites(src, tier=tier))
    selected = [*plan["gates"], *plan["suites"], *plan["profiles"]]
    return dict(ok=not errors, errors=errors, selected=selected, tier_plan=plan,
                ctest=expected, test_options=TEST_OPTIONS, performance=metrics,
                runtime2d_suites=clean["RUNTIME2D_SUITES"], window_profiles=WINDOW_PROFILES)


def ledger(src, results, frozen, active=None, tier="all", *, inventory_only=False):
    histories = {}
    for stage, dirs in EVIDENCE.items():
        histories[stage] = []
        for folder in dirs.split():
            rel = folder + "/evidence.md"
            data = (src / rel).read_text(encoding="utf-8") if rel in frozen else ""
            histories[stage].append(dict(path=rel, sha256=frozen.get(rel), title=data.splitlines()[0] if data else None,
                                         status="historical_only" if data else "unverified"))
    metrics = {r["name"]: r["metrics"] for r in results if r["status"] == "pass" and r.get("metrics")}
    detectors = metrics.get("sust04_crash_diag", {}).get("sanitizer_selfcheck", {}).get("emscripten_wasm32", {})
    if inventory_only:
        # Source discovery is independent of machine-local history and Brotli.
        combined = dict(input=str(COMBINED_DIR), cells=[], status="not_run")
        modules = []
        c41 = dict(history="not_run", current_batch="not_run", path=str(TEMP / "c41_swap/summary.json"))
    else:
        combined = combined_shells(src)
        modules = historical_modules(src)
        c41 = c41_evidence(combined, metrics.get("c41_swap"))
    for control in [*modules, combined]:
        control["scope"] = "historical_only"
    ran = set(metrics)
    manifest = suite_inventory(frozen, SUITES if active is None else active, results, tier=tier)
    coverage = {
        "E01": ["bundle", "android", "web_host"],
        "E02": ["fuzz04", "reload_dascript", "dascript_aot", "e2e_script_ui"],
        "E03": ["rhi", "rhi_gles3", "vulkan_android"],
        "E04": ["render2d_gpu", "ui", "e2e_script_ui"],
        "E05": ["runtime", "fuzz04", "reload", "reload_dascript",
                "entity_handle_compat", "abi_compat", "sust01_container_san", "sust03_compat_migration", "sust04_crash_diag"],
        "E07": ["device", "final_device"],
        "E08": ["blind", "reload", "reload_dascript"],
        "E09": ["bundle", "export", "android", "c41_swap", "web_host"],
    }
    standalone = []
    for key, entry in SEPARATE_EVIDENCE_SUITES.items():
        evidence = entry.rpartition("/")[0] + "/evidence.md"
        present = entry in frozen and evidence in frozen
        standalone.append(dict(
            name=key, entry=entry, evidence=evidence, entry_exists=entry in frozen,
            evidence_exists=evidence in frozen, status="not_run" if present else "missing",
            detail="Separate run required for this revision" if present else "Missing standalone script or evidence",
        ))
    return dict(roadmap=dict(path="docs/roadmap.md", sha256=frozen["docs/roadmap.md"], sections="1.3, 3, 4.1-4.4"),
                suite_inventory=manifest, ci=ci_inventory(src, tier), c41_swap=c41, standalone_suites=standalone,
                local_inputs_only={key: [n for n in names if n in ran] for key, names in coverage.items()},
                missing_or_failed_inputs={key: [n for n in names if n not in ran] for key, names in coverage.items()},
                evidence=histories, historical_modules=modules,
                combined_shells=combined,
                gates=[dict(metric=m, target=t, reason="No reviewed evidence for this Web artifact",
                            measured=None, status="unverified") for m, t in PRODUCT_REQUIREMENTS.items()],
                wasm_sanitizers={k: detectors.get(k, {}).get("status", "unverified") for k in ("address", "undefined", "leak")},
                hardware=hardware_gaps(), status="unreviewed")


def inventory_complete(audit):
    """Validate this checkout without requiring external benchmark archives."""
    manifest = audit["suite_inventory"]
    return (audit.get("ci", {}).get("ok") is True and not manifest.get("missing_required", True)
            and not manifest.get("missing_registered")
            and manifest.get("required", 0) > 0 and manifest["selected"] >= manifest["required"]
            and manifest["counts"]["missing_script"] == 0 and manifest["uncategorized"] == 0
            and all(row["entry_exists"] and row["evidence_exists"] for row in audit["standalone_suites"]))


def nonblank(value):
    return isinstance(value, str) and bool(value.strip())


def valid_digest(value):
    return isinstance(value, str) and bool(re.fullmatch("[0-9a-f]{64}", value))


def valid_measurement(value):
    """Zero is a measurement. A flag, an empty value or a non-finite sample is not."""
    if isinstance(value, list):
        return bool(value) and all(valid_measurement(v) for v in value)
    if isinstance(value, dict):
        return bool(value) and all(nonblank(k) and valid_measurement(v) for k, v in value.items())
    return type(value) is int or (type(value) is float and math.isfinite(value)) or nonblank(value)


def complete_release_inventory(inv):
    """Reconcile counts with actual passing entries, including optional extra suites."""
    if inv.get("tier") not in ("all", "release") or inv.get("uncategorized") != 0:
        return False
    paths, names = set(), set()
    outside = 0
    for row in inv.get("rows", []):
        path, name = row.get("script"), row.get("name")
        if not nonblank(path) or path in paths or not valid_digest(row.get("sha256")):
            return False
        paths.add(path)
        if row.get("state") == "outside_batch":
            if name is not None or row.get("registered_name") is not None or path not in OUTSIDE_BATCH_CLASSIFICATION:
                return False
            outside += 1
        elif (row.get("state") != "pass" or not nonblank(name) or name in names
              or row.get("registered_name") != (name if name in SUITES else None)
              or (name in SUITES and SUITES[name] != path)):
            return False
        else:
            names.add(name)
    counts = inv.get("counts", {})
    expected = {"pass": len(names), "fail": 0, "not_run": 0, "outside_batch": outside, "missing_script": 0}
    return (inv.get("required") == len(SUITES) and inv.get("selected") == len(names)
            and inv.get("discovered") == len(paths) and not inv.get("uncategorized_scripts")
            and all(type(counts.get(k)) is int and counts[k] == v for k, v in expected.items()))


def evaluate_gates(engineering_ok, audit, gate_mode="engineering", *, inventory_only=False):
    """Explicitly separate engineering_regression_gate from product_release_gate.

    - engineering_regression_gate: 'pass' | 'fail' | 'not_run'
    - product_release_gate       : 'approved' | 'blocked' | 'fail'
    - Exit code semantics:
        * --gate-mode engineering: 0 iff engineering_ok (prints product_release_gate=BLOCKED prominently)
        * --gate-mode release    : fail-closed -> 0 ONLY when engineering_ok AND product_release_gate == 'approved';
                                   1 on engineering failure, 2 when product_release_gate is 'blocked'.
    """
    require(gate_mode in GATE_MODES, f"unknown gate mode {gate_mode}")
    release_blockers = []
    inv = audit.get("suite_inventory", {})
    empty = inventory_only or (not inv.get("counts", {}).get("pass") and not inv.get("counts", {}).get("fail"))
    if empty:
        release_blockers.append(dict(
            category="execution",
            target="engineering_suites",
            status="not_run",
            detail="No engineering suites were executed",
        ))
    if inv.get("missing_required") or inv.get("missing_registered") or audit.get("ci", {}).get("ok") is False:
        release_blockers.append(dict(category="inventory", target="required", status="fail",
                                     detail="Incomplete CI or verifier inventory"))
    if inv.get("counts", {}).get("missing_script", 0) > 0:
        release_blockers.append(dict(
            category="inventory",
            target="suite_inventory.missing_script",
            status="fail",
            detail=f"{inv['counts']['missing_script']} registered verifier scripts missing",
        ))
    if inv.get("uncategorized", 0) > 0:
        release_blockers.append(dict(
            category="inventory",
            target="outside_batch.uncategorized",
            status="fail",
            detail=f"{inv['uncategorized']} uncategorized outside_batch scripts",
        ))
    for d in audit.get("standalone_suites", []):
        if d.get("status") != "pass":
            release_blockers.append(dict(
                category="standalone_evidence",
                target=d.get("name"),
                status=d.get("status", "not_run"),
                detail=d.get("detail"),
            ))
    package = audit.get("web_artifact_sha256")

    def same_package(row):
        return (all(nonblank(audit.get(k)) and row.get(k) == audit[k] for k in ("revision", "batch_id"))
                and valid_digest(package)
                and row.get("artifact_sha256") == package)

    def measured_for_package(row):
        return row.get("status") == "pass" and valid_measurement(row.get("measured")) and same_package(row)

    for g in audit.get("gates", []):
        if not measured_for_package(g):
            release_blockers.append(dict(
                category="budget_or_gate",
                target=g.get("metric"),
                status=g.get("status"),
                detail=g.get("reason"),
            ))
    for h in audit.get("hardware", []):
        if not measured_for_package(h):
            release_blockers.append(dict(
                category="browser_evidence",
                target=f"{h.get('host')} :: {h.get('metric')}",
                status=h.get("status"),
                detail="Required measurement on the same Web artifact: " + str(h.get("target")),
            ))
    # Require every current control once. An empty list, a lower CI tier,
    # or two desktop rows cannot substitute for a mobile browser result.
    def check_coverage(label, actual, expected):
        if len(actual) != len(expected) or set(actual) != set(expected):
            release_blockers.append(dict(category="coverage", target=label, status="incomplete",
                                         detail="Missing, duplicate or unexpected release evidence"))

    if not complete_release_inventory(inv):
        release_blockers.append(dict(category="inventory", target="release", status="incomplete",
                                     detail="A complete release-tier inventory is required"))
    check_coverage("registered suites",
                   [(r.get("registered_name"), r.get("script")) for r in inv.get("rows", [])
                    if r.get("state") == "pass" and r.get("registered_name") in SUITES], SUITES.items())
    check_coverage("standalone suites", [r.get("name") for r in audit.get("standalone_suites", [])],
                   SEPARATE_EVIDENCE_SUITES)
    check_coverage("product controls", [r.get("metric") for r in audit.get("gates", [])], PRODUCT_REQUIREMENTS)
    check_coverage("browser matrix", [(r.get("host"), r.get("metric")) for r in audit.get("hardware", [])],
                   [(host, metric) for host in WEB_HOSTS for metric in WEB_METRICS])

    # The local runner may report observations but cannot provide authorization.
    if audit.get("status") != "approved":
        release_blockers.append(dict(category="ledger", target="ledger.status",
                                     status=audit.get("status") or "unreviewed",
                                     detail="Independent Web release approval required"))

    if not inventory_only:
        # A true caller flag cannot substitute for a non-empty, completed plan.
        engineering_ok = (engineering_ok and inv.get("selected", 0) > 0
                          and inv.get("counts", {}).get("pass", 0) == inv["selected"]
                          and all(inv["counts"].get(k, 0) == 0 for k in ("fail", "not_run"))
                          and inv.get("uncategorized") == 0 and not inv.get("missing_required")
                          and not inv.get("missing_registered")
                          and not inv.get("counts", {}).get("missing_script", 0)
                          and audit.get("ci", {}).get("ok") is True)
    if empty:
        engineering_gate = "not_run"
        product_gate = "blocked"
    elif not engineering_ok:
        engineering_gate = "fail"
        product_gate = "fail"
    else:
        engineering_gate = "pass"
        product_gate = "blocked" if release_blockers else "approved"

    if gate_mode == "engineering":
        exit_code = EXIT_OK if engineering_ok else EXIT_ENGINEERING_FAIL
    else:
        if empty:
            exit_code = EXIT_RELEASE_BLOCKED
        elif not engineering_ok:
            exit_code = EXIT_ENGINEERING_FAIL
        elif product_gate != "approved":
            exit_code = EXIT_RELEASE_BLOCKED
        else:
            exit_code = EXIT_OK

    return dict(
        gate_mode=gate_mode,
        engineering_regression_gate=engineering_gate,
        product_release_gate=product_gate,
        release_blocker_count=len(release_blockers),
        release_blockers=release_blockers,
        exit_code=exit_code,
    )


def markdown(report):
    audit = report["ledger"]
    provenance = ("Inventory snapshot only. No suite was executed and no source copy was frozen."
                  if report.get("scope") == "inventory_only" else
                  "Paths are relative to this batch. inputs.json pins the frozen sources and path relocations.")
    gate_mode = report.get("gate_mode", "engineering")
    eng_gate = report.get("engineering_regression_gate", report.get("local_regression", "not_run"))
    prod_gate = report.get("product_release_gate", report.get("status", "blocked"))
    blocker_count = report.get("gates", {}).get("release_blocker_count", len(audit.get("gates", [])) + len(audit.get("hardware", [])))
    exit_code = report.get("exit_code", 0)
    lines = ["# TASK-006-03 · REG-01 / REG-02", "", f"Batch {report['revision']} on {report['host']}.",
             f"Gate mode `{gate_mode}`. `engineering_regression_gate={eng_gate.upper()}`. "
             f"**`product_release_gate={prod_gate.upper()}`** (`release_blockers={blocker_count}`, `exit_code={exit_code}`). "
             f"Local regression {report['local_regression']}. Overall {report['status']}. "
             + provenance,
             "", "## Dual-Gate Verdict", "",
             "| Gate | Status | Semantics |", "|---|---|---|",
             f"| `engineering_regression_gate` | `{eng_gate.upper()}` | Selected engineering suites, root CTest builds, docs & integrity checks |",
             f"| `product_release_gate` | **`{prod_gate.upper()}`** | Desktop and physical mobile WebGL2 release readiness ({blocker_count} unresolved blockers) |",
             f"| `gate_mode` / `exit_code` | `{gate_mode}` / `{exit_code}` | `engineering` exits 0 on engineering pass; `release` fails closed (exit 2) unless product_release_gate=APPROVED |",
             "", "| Suite | Exit codes | Local | Input / raw results |", "|---|---|---|---|"]
    for r in report["results"]:
        codes = [c["exit_code"] for c in r["commands"]]
        lines.append(f"| {r['name']} | {codes} | {r['status']} | {r['name']}/audit.json |")
    runtime = next((r for r in report["results"] if r["name"] == "runtime_2d" and r["status"] == "pass"), None)
    if runtime and report.get("scope") != "inventory_only":
        wasm = runtime["metrics"]["wasmTests"]
        lines += ["", f"Runtime2D executed {len(wasm['inProcessCases'])} in-process suites and "
                      f"{len(wasm['childPrograms'])} separate child programs. "
                      "See runtime_2d/run.log for the named cases."]
    if "evidence_files" in report:
        lines += ["", "## Archive readback", "",
                  f"Keep budget_audit.json and all {len(report['evidence_files'])} relative paths in "
                  f"its evidence_files SHA-256 manifest. Invalid evidence: {report['invalid_evidence']}."]
        if readback := report.get("archive_readback"):
            status = "PASS" if readback.get("ok") else f"FAIL ({readback.get('error', 'unknown')})"
            lines.append(f"Post-run archive readback: `{status}` "
                         f"(verified={readback.get('verified', 0)}, files={readback.get('files', 0)}).")
        if pruned := report.get("archive_pruned"):
            lines.append(f"Pruned unreferenced artifacts: removed {pruned.get('removed_files', 0)} files "
                         f"and {pruned.get('removed_dirs', 0)} directories; kept all {pruned.get('kept_files', 0)} protected paths.")
    scope = audit["suite_inventory"]
    if ci := audit.get("ci"):
        lines += ["", "## Local checks (inventory only)", "",
                  f"Selected {len(ci['selected'])} checks. CTest {len(ci['ctest'])}. "
                  f"Performance metrics {sum(map(len, ci['performance'].values()))}. "
                  f"Runtime2D historical minimum of {ci['runtime2d_suites']} in-process suites. "
                  f"Chrome verification is required separately. Window profiles {ci['window_profiles']}.",
                  f"Missing mandatory suites {scope['missing_required']}. Configuration errors {ci['errors']}."]
    lines += ["", "## Verifier inventory", "", scope["scope"],
              f"Tier `{scope.get('tier', 'all')}`. Selected {scope['selected']} of {scope['discovered']}. "
              f"Counts {scope['counts']}. Tier counts {scope.get('tier_counts', {})}.",
              f"Outside-batch classification {scope.get('outside_batch_counts', {})} "
              f"(unregistered={scope.get('unregistered_outside_counts', {})}, `uncategorized={scope.get('uncategorized', 0)}`).",
              "Only selected, successful runs contribute local evidence. Product approval is independent.",
              "", "| Script | Registered Suite | CI Tier | Batch state | Outside category | Rationale | Prior documentation |",
              "|---|---|---|---|---|---|---|"]
    for row in scope["rows"]:
        lines.append(
            f"| {row['script']} | {row.get('registered_name') or row.get('name') or '—'} | "
            f"{row.get('ci_tier', 'outside_batch')} | {row['state']} | "
            f"{row.get('outside_category') or '—'} | {row.get('outside_rationale') or '—'} | "
            f"{row['history'] or 'missing'} |"
        )
    lines += ["", "## Root Release builds in bytes", "",
              "Independent static libraries and test/headless binaries. No shipping-size inference.",
              "", "| Profile | Archives | WASM | JS | CTest executed |", "|---|---|---|---|---|---|"]
    for r in report["results"]:
        if r["name"] in PROFILES and r["status"] == "pass":
            m = r["metrics"]
            cells = [f"{k['bytes']} ({k['count']} files)" if k["count"] else "—" for k in m["groups"].values()]
            lines.append(f"| {r['name']} | {' | '.join(cells)} | {len(m['ctest']['tests'])} |")
    lines += ["", "## Roadmap §4.1.1 · isolated M0 controls, Windows / Node wasm32", "",
              "Scope: historical_only. Brotli q11 lgwin22. Signed difference from 1,200,000 B. Never add across modules.",
              "", "| Input | Raw B | Brotli B | Difference B | Verification |", "|---|---|---|---|---|"]
    for r in audit["historical_modules"]:
        w = r.get("wasm", {})
        lines.append(f"| {r['input']}/nova_{r['name']}.wasm | {w.get('raw')} | {w.get('brotli')} | "
                     f"{r.get('delta_bytes')} | {r['status']} {r.get('error', '')} |")
    comb = audit.get("combined_shells", {})
    lines += ["", "## Roadmap §4.1.1 · combined WebGL2 shells, Chrome 158 (sealed archive)", "",
              f"Archive {comb.get('input')} · status `{comb.get('status')}` · historical_only. {comb.get('error', '')} "
              "The original archive predates the separate C41 Chrome swap test.",
              f"C41 standalone swap history: {audit['c41_swap']['history']}. "
              f"Current C41 batch: {audit['c41_swap']['current_batch']}. No mobile evidence inferred.", "",
              "| Cell | Role | WASM raw / Brotli B | Delta vs 1.2M B | First-screen Brotli B | Original swap test | Original status |",
              "|---|---|---:|---:|---:|---|---|"]
    for c in comb.get("cells", []):
        w = c.get("wasm", {})
        lines.append(f"| {c['cell']} | {c['role']} | {w.get('raw')} / {w.get('brotli')} | "
                     f"{c.get('delta_bytes')} | {c.get('first_screen_brotli')} | {c.get('swap_b_verified')} | {c.get('status')} |")
    if comb.get("cold_start"):
        lines += ["", "Chrome COST-03 cold-start (<1500 ms target) & desktop idle RSS delta:", ""]
        for cell, cs in comb["cold_start"].items():
            rss = comb.get("idle_rss", {}).get(cell, {})
            lines.append(f"- `{cell}` cold-start: `{cs['under1500']}/{cs['completed']}` <1500 ms "
                         f"(median {cs['median_ms']:.1f} ms, p95 {cs['p95_ms']:.1f} ms, max {cs['max_ms']:.1f} ms, "
                         f"`{cs['status']}`); idle process-tree RSS delta `{rss.get('delta_bytes')}` B.")
    lines += ["", "## Missing evidence", "", f"WASM detectors {audit['wasm_sanitizers']}.", "",
              "| Host / reason | Metric | Target | Status |", "|---|---|---|---|"]
    for r in audit["gates"] + audit["hardware"]:
        lines.append(f"| {r.get('host', r.get('reason'))} | {r['metric']} | {r['target']} | {r['status']} |")
    lines += ["", "## Release blockers", ""]
    for blocker in report["gates"]["release_blockers"]:
        lines.append(f"- {blocker['target']} ({blocker['status']}) · {blocker['detail']}")
    lines += ["", "## Historical evidence only", ""]

    for stage, entries in audit["evidence"].items():
        lines.extend(f"- {stage} · {r['path']} · {r['status']} · {r['sha256']}" for r in entries)
    return "\n".join(lines) + "\n"


def resolve_active_suites(src, include_reserved=False, extra=None, tier="all"):
    """Build the ordered suite map for a run, filtered by cumulative CI execution tier."""
    require(tier in TIER_CHOICES, f"invalid CI tier {tier}")
    active = {name: rel for name, rel in SUITES.items() if tier_includes(tier, SUITE_TIERS[name])}
    if include_reserved:
        for name, rel in RESERVED_SUITES.items():
            if (src / rel).is_file():
                active[name] = rel
    for spec in extra or ():
        require("=" in spec, f"invalid --extra-suite format (expected name=relpath): {spec}")
        name, rel = spec.split("=", 1)
        name, rel = name.strip(), rel.strip().replace("\\", "/")
        require(re.fullmatch(r"[a-z][a-z0-9_-]*", name) and name not in {*SUITES, *active, *GATES, *PROFILES, "s", "cache"}
                and re.fullmatch(r"(?:[\w-]+/)+verify(?:_\w+)?\.py", rel)
                and not re.search(r"(?:^|[/_-])(?:native|windows|mingw|animation|save|examples?|showcase|minigame)(?:[/_-]|$)",
                                  name + "/" + rel, re.I)
                and rel not in SUITES.values() and rel not in active.values()
                and rel != "tests/final-review/verify.py"
                and (src / rel).resolve().is_relative_to(src.resolve()) and (src / rel).is_file(),
                f"invalid extra suite {spec}")
        active[name] = rel
    return active


def tier_plan(tier, active_suites):
    """Return active gates, profiles, and tiered summary for the requested CI tier."""
    require(tier in TIER_CHOICES, f"invalid CI tier {tier}")
    active_gates = [name for name in GATES if tier_includes(tier, GATE_TIERS[name])]
    active_profiles = [name for name in PROFILES if tier_includes(tier, PROFILE_TIERS[name])]
    return dict(
        tier=tier,
        planned=len(active_gates) + len(active_profiles) + len(active_suites),
        adapters={n: "tests/final-review/android_ndk.py" for n in ("rhi_gles3", "vulkan_android")
                  if n in active_suites},
        gates=active_gates,
        profiles=active_profiles,
        suites=list(active_suites),
        by_tier={
            t: dict(
                gates=[g for g in active_gates if GATE_TIERS[g] == t],
                profiles=[p for p in active_profiles if PROFILE_TIERS[p] == t],
                suites=[s for s in active_suites if SUITE_TIERS.get(s) == t],
            )
            for t in CI_TIERS
        },
    )


def engineering_checks(audit, active, drift):
    # In-tree evidence remains mandatory. External controls are historical only.
    required_docs = {stage: [f"{folder}/evidence.md" for folder in paths.split()]
                     for stage, paths in EVIDENCE.items()}
    recorded_docs = {stage: [r["path"] for r in rows] for stage, rows in audit["evidence"].items()}
    return (not drift and inventory_complete(audit) and recorded_docs == required_docs
            and audit["suite_inventory"]["counts"]["pass"] == len(active)
            and ("c41_swap" not in active or audit["c41_swap"]["current_batch"] == "pass_chrome_only")
            and all(r["status"] == "historical_only" for rows in audit["evidence"].values() for r in rows))


def archive_inputs(out):
    files = {}
    for name in ("inputs.json", "plan.json"):
        path = out / name
        require(path.resolve().parent == out.resolve(), f"external archive input: {name}")
        files[name] = digest(path)
    plan, inputs = read(out / "plan.json"), read(out / "inputs.json")
    if "vendor_lock" in plan or "vendor_lock" in inputs or (out / VENDOR_LOCK).exists():
        record = vendor_record(out)
        require(plan.get("vendor_lock") == inputs.get("vendor_lock") == record
                and "wasm_budget_2d" in plan["expected"], "vendor lock mismatch")
        files[VENDOR_LOCK] = record["sha256"]
    return files


def protected_archive_paths(out, report):
    """Return all relative archive paths that post-run cleanup must never delete."""
    root = Path(out).resolve()
    recorded = report.get("evidence_files")
    require(isinstance(recorded, dict) and recorded, "evidence_files manifest absent or empty")
    require("inputs.json" in recorded and "plan.json" in recorded,
            "evidence_files manifest missing inputs.json or plan.json")
    protected = {"budget_audit.json", "budget_audit.md"}
    for rel, expected_sha in recorded.items():
        require(isinstance(rel, str) and rel and "\\" not in rel
                and not Path(rel).is_absolute()
                and ".." not in Path(rel).parts
                and Path(rel).as_posix() == rel,
                f"invalid evidence path: {rel}")
        require(isinstance(expected_sha, str) and re.fullmatch("[0-9a-f]{64}", expected_sha),
                f"invalid evidence digest for {rel}")
        candidate = root / rel
        require(candidate.resolve() == root / rel and candidate.resolve().is_relative_to(root),
                f"external or redirected evidence path: {rel}")
        protected.add(rel)
    return protected


def prune_unreferenced_artifacts(out, report):
    """Remove only scratch files not referenced by budget_audit.json; never delete checked artifacts."""
    root = Path(out).resolve()
    protected = protected_archive_paths(root, report)
    recorded = report["evidence_files"]
    # Pre-flight: refuse cleanup if any referenced artifact is already missing or mutated.
    for rel, expected_sha in sorted(recorded.items()):
        path = root / rel
        require(path.is_file() and not path.is_symlink() and path.resolve() == path,
                f"missing or redirected protected artifact before cleanup: {rel}")
        require(digest(path) == expected_sha,
                f"protected artifact digest mismatch before cleanup: {rel}")
    # A partial manifest can have entirely valid hashes. Recompute the complete
    # evidence set before deleting anything, including files omitted by mistake.
    verify_archive_readback(root)
    require(read(root / "budget_audit.json")["evidence_files"] == recorded,
            "cleanup manifest differs from archived evidence")
    # os.walk(followlinks=False) may still descend into Windows junctions.
    # Validate every directory before starting the bottom-up deletion pass.
    directories = []
    for dirpath, dirnames, filenames in os.walk(root, topdown=True, followlinks=False):
        current = Path(dirpath)
        for name in dirnames:
            sub = current / name
            require(not sub.is_symlink() and sub.resolve() == sub,
                    f"redirected scratch directory before cleanup: {sub}")
        directories.append((current, filenames))
    removed_files = 0
    removed_dirs = 0
    for current, filenames in reversed(directories):
        require(current.resolve() == current, f"redirected scratch directory during cleanup: {current}")
        for name in filenames:
            path = current / name
            rel = path.relative_to(root).as_posix()
            if rel in protected:
                continue
            path.unlink()
            removed_files += 1
        if current != root and not any(current.iterdir()):
            current.rmdir()
            removed_dirs += 1
    # Post-flight: prove every referenced artifact survives intact and full archive readback passes.
    for rel, expected_sha in sorted(recorded.items()):
        path = root / rel
        require(path.is_file() and digest(path) == expected_sha,
                f"protected artifact lost during cleanup: {rel}")
    readback = verify_archive_readback(root)
    return dict(kept_files=len(protected), removed_files=removed_files, removed_dirs=removed_dirs,
                verified=readback["verified"], files=readback["files"])


def verify_archive_readback(directory):
    """Read-only engineering check. Never run code from an archive or grant product approval."""
    out = Path(directory).resolve()
    summary = out / "budget_audit.json"
    require(summary.resolve() == summary, "redirected budget audit")
    report = read(summary)
    files = archive_inputs(out)
    plan, inputs = read(out / "plan.json"), read(out / "inputs.json")
    tier, audit, results = report["tier"], report["ledger"], report["results"]
    frozen = inputs["relocated"]
    revision = sha256(json.dumps(frozen, sort_keys=True).encode()).hexdigest()
    batch_id = report["batch_id"]
    require(inputs["revision"] == report["revision"] == audit["revision"] == revision
            and audit["batch_id"] == batch_id and plan["tier"] == tier, "archive identity mismatch")
    active = resolve_active_suites(ROOT, tier=tier)
    standard_plan = tier_plan(tier, active)
    for name in plan["extra"]:
        require(re.fullmatch(r"[a-z][a-z0-9_-]*", name)
                and name not in {*SUITES, *active, *GATES, *PROFILES, "s", "cache"}, "invalid extra suite")
        entry, = (r["script"] for r in audit["suite_inventory"]["rows"] if r["name"] == name)
        require(entry in frozen and entry not in active.values()
                and [r.get("extra_script") for r in results if r["name"] == name] == [entry],
                "invalid extra verifier")
        active[name] = entry
    expected = [*GATES, *active, *PROFILES]
    require(plan["tier_plan"] == report["tier_plan"] == tier_plan(tier, active), "archive tier plan mismatch")
    failed = []
    ok = batch_gate(expected, results, revision, batch_id, out, evidence_files=files, invalid=failed)
    recorded = report.get("evidence_files", {})
    require(recorded, f"batch_gate={ok}, invalid={failed}, evidence_files manifest absent")
    if not ok or files != recorded:
        # A failing reader may stop before visiting other intact files in the same suite.
        changed = sorted(k for k in files.keys() & recorded.keys() if files[k] != recorded[k])
        missing, unchecked = [], []
        for key in sorted(recorded.keys() - files.keys()):
            path = out / key
            require(path.resolve().is_relative_to(out), "external evidence path")
            (unchecked if path.is_file() else missing).append(key)
        raise ValueError(f"batch_gate={ok}, invalid={failed}, missing={missing}, changed={changed}, "
                         f"unchecked={unchecked}, unlisted={sorted(files.keys() - recorded.keys())}")
    # Validate all recorded evidence_files entries are strictly local relative paths with valid digests.
    protected_archive_paths(out, report)
    # An engineering archive cannot be promoted by editing its own ledger.
    require(audit.get("status") == "unreviewed", "unexpected engineering archive approval")
    # Old engineering-only archives may lack the dual-gate summary. If a
    # decision is recorded, every representation must agree with the ledger.
    fields = ("gate_mode", "product_release_gate", "exit_code")
    if ("gate_mode" in plan or audit.get("status") == "approved"
            or any(k in report for k in (*fields, "gates", "status"))):
        mode = plan.get("gate_mode", report.get("gate_mode"))
        rechecked = evaluate_gates(True, audit, gate_mode=mode)
        require(report.get("local_regression") == "pass"
                and report.get("status") == rechecked["product_release_gate"]
                and all(report.get(k) == rechecked[k] for k in fields)
                and report.get("gates") == rechecked
                and (audit.get("status") != "approved" or rechecked["product_release_gate"] == "approved"),
                "tampered product_release_gate or inconsistent archive summary")
    require(report["engineering_regression_gate"] == "pass" and not report.get("invalid_evidence")
            and audit["ci"]["tier_plan"] == standard_plan
            and all(r["sha256"] and frozen.get(r["path"]) == r["sha256"]
                    for rows in audit["evidence"].values() for r in rows)
            and audit["suite_inventory"] == suite_inventory(frozen, active, results, tier)
            and engineering_checks(audit, active, report["frozen_changes"]), "engineering audit incomplete")
    return dict(tier=tier, verified=len(expected), files=len(files), revision=revision, batch_id=batch_id)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    destination = parser.add_mutually_exclusive_group(required=True)
    destination.add_argument("--output", type=Path)
    destination.add_argument("--verify-archive", type=Path, metavar="DIR",
                             help="Read back all recorded engineering evidence without running suites")
    parser.add_argument("--tier", choices=TIER_CHOICES,
                        help="CI execution tier filter: pr, nightly, release, or all (default: all)")
    parser.add_argument("--vendor-lock", type=Path,
                        help="Freeze five daScript SHA-256 pins for a run including wasm_budget_2d")
    parser.add_argument("--gate-mode", choices=GATE_MODES, default="engineering",
                        help="Gate exit semantics: engineering (exit 0 on engineering pass while marking product_release_gate=BLOCKED) "
                             "or release (fail-closed exit 2 whenever product_release_gate != approved)")
    parser.add_argument("--include-reserved", action="store_true",
                        help="Include future reserved suites. GPU and AOT checks now run by default.")
    parser.add_argument("--inventory-only", action="store_true", help="Audit source inventory without executing suites or reading external archives")
    parser.add_argument("--prune-unreferenced", action="store_true",
                        help="After a passing engineering run, safely remove unreferenced scratch files while preserving every path in evidence_files")
    parser.add_argument("--extra-suite", action="append", default=[],
                        help="Register an additional verified suite as name=relative/verify.py")
    review = parser.add_mutually_exclusive_group()
    review.add_argument("--review-evidence", type=Path, help="Collect independent Web observations after engineering readback")
    review.add_argument("--review-archive", type=Path, help="Recompute a detached Web observation archive")
    parser.add_argument("--review-output", type=Path, help="New directory for detached observations")
    parser.add_argument("--web-artifact", type=Path, help="Actual frozen Web package, required for both review modes")
    args = parser.parse_args()
    packet = args.review_evidence or args.review_archive
    if ((packet and (not args.verify_archive or not args.web_artifact))
            or bool(args.review_output) != bool(args.review_evidence) or (args.web_artifact and not packet)):
        parser.error("review requires --verify-archive, --web-artifact and either --review-evidence with "
                     "--review-output, or --review-archive")
    if args.verify_archive is not None:
        if (args.inventory_only or args.include_reserved or args.extra_suite or args.vendor_lock
                or args.prune_unreferenced or args.gate_mode != "engineering"):
            parser.error("--verify-archive is a standalone engineering readback")
        try:
            if packet:
                summary_path = args.verify_archive / "budget_audit.json"
                before = digest(summary_path)
            summary = verify_archive_readback(args.verify_archive)
            require(args.tier in (None, summary["tier"]), "requested tier differs from archive")
            if packet:
                from review_evidence import collect
                controls = {(None, metric) for metric in PRODUCT_REQUIREMENTS}
                controls.update((h["host"], h["metric"]) for h in hardware_gaps())
                result = collect(args.verify_archive, summary, controls, args.web_artifact, packet, args.review_output)
                require(before == result["budget_audit_sha256"] == digest(summary_path), "changed engineering batch")
                print("Web observations checked:", len(result["observations"]),
                      "independent approval pending; product_release_gate=BLOCKED; N04 not evaluated")
        except (OSError, KeyError, TypeError, ValueError, AttributeError, IndexError, ET.ParseError) as error:
            print("Archive readback FAIL:", error, file=sys.stderr)
            return EXIT_ENGINEERING_FAIL
        print("Archive readback PASS", summary)
        return EXIT_OK
    if args.inventory_only and args.prune_unreferenced:
        parser.error("--prune-unreferenced cannot be combined with --inventory-only")
    args.tier = args.tier or "all"
    if args.vendor_lock:
        if args.inventory_only or not tier_includes(args.tier, SUITE_TIERS["wasm_budget_2d"]):
            parser.error("--vendor-lock requires a run including wasm_budget_2d")
        if os.environ.get("NOVA_ALLOW_CUSTOM_DAS_ARCHIVES", "").strip() == "1":
            parser.error("--vendor-lock cannot be used with NOVA_ALLOW_CUSTOM_DAS_ARCHIVES=1")
    out = args.output.resolve()
    repo = ROOT.parent if (ROOT.parent / ".git").exists() else ROOT
    if out.is_relative_to(repo) or repo.is_relative_to(out):
        parser.error(f"output directory must be outside repository {repo}: {out}")
    if out.exists() and any(out.iterdir()):
        parser.error("refusing to overwrite a prior batch; choose a new directory")
    out.mkdir(parents=True, exist_ok=True)
    if args.inventory_only:
        active = resolve_active_suites(ROOT, args.include_reserved, args.extra_suite, tier=args.tier)
        tplan = tier_plan(args.tier, active)
        frozen = inventory(ROOT)
        audit = ledger(ROOT, [], frozen, active, tier=args.tier, inventory_only=True)
        inventory_ok = inventory_complete(audit)
        gate = evaluate_gates(inventory_ok, audit, gate_mode=args.gate_mode, inventory_only=True)
        report = dict(results=[], ledger=audit, tier=args.tier, tier_plan=tplan,
                      gate_mode=args.gate_mode,
                      engineering_regression_gate=gate["engineering_regression_gate"],
                      product_release_gate=gate["product_release_gate"],
                      gates=gate,
                      exit_code=gate["exit_code"],
                      local_regression="not_run", status=gate["product_release_gate"],
                      revision=sha256(json.dumps(frozen, sort_keys=True).encode()).hexdigest(),
                      host=platform.node(), scope="inventory_only")
        save(out / "inventory.json", report)
        (out / "inventory.md").write_text(markdown(report), encoding="utf-8")
        print("Inventory only", f"tier={args.tier}", f"gate_mode={args.gate_mode}",
              f"engineering_regression_gate={gate['engineering_regression_gate'].upper()}",
              f"product_release_gate={gate['product_release_gate'].upper()}",
              f"ci.ok={audit['ci']['ok']}", f"uncategorized={audit['suite_inventory']['uncategorized']}",
              audit["suite_inventory"]["counts"],
              audit["suite_inventory"]["outside_batch_counts"],
              audit["c41_swap"], f"exit_code={gate['exit_code']}")
        return gate["exit_code"]
    env, em, ninja = environment()
    env.pop("NOVA_VENDOR_LOCK", None)  # Only an explicit, frozen lock may override historical pins.
    src, frozen, revision = freeze(out, em, ninja)
    print("Frozen", revision, flush=True)
    active_suites = resolve_active_suites(src, args.include_reserved, args.extra_suite, tier=args.tier)
    tplan = tier_plan(args.tier, active_suites)
    active_gates = tplan["gates"]
    active_profiles = tplan["profiles"]
    extra_serial = [name for name in active_suites if name not in SUITES]
    names = [*active_gates, *active_suites, *active_profiles]
    batch_id = uuid.uuid4().hex
    plan = dict(revision=revision, batch_id=batch_id, tier=args.tier, gate_mode=args.gate_mode,
                tier_plan=tplan, expected=names, reserved=sorted(RESERVED_SUITES), extra=extra_serial)
    if args.vendor_lock:
        try:
            plan["vendor_lock"] = freeze_vendor_lock(out, args.vendor_lock, env)
        except (OSError, ValueError) as error:
            parser.error(f"invalid vendor lock: {error}")
    save(out / "plan.json", plan)

    def run(name):
        return execute(name, src, out, revision, batch_id, env, em, active_suites)

    scheduled_set = set(active_suites) | set(active_profiles)
    results = [run(name) for name in active_gates]
    # No simultaneous browser, GPU or performance runs.
    with ThreadPoolExecutor(max_workers=2) as pool:
        for group in PARALLEL_GROUPS:
            selected_group = [n for n in group if n in scheduled_set]
            if selected_group:
                results.extend(pool.map(run, selected_group))
    serial_targets = [n for n in SERIAL_SUITES if n in scheduled_set] + extra_serial
    results.extend(run(name) for name in serial_targets)
    results.sort(key=lambda r: names.index(r["name"]))
    audit = ledger(src, results, frozen, active_suites, tier=args.tier)
    audit.update(revision=revision, batch_id=batch_id)
    after = inventory(src)
    drift = sorted(k for k in after.keys() | frozen.keys() if after.get(k) != frozen.get(k))
    evidence_files = archive_inputs(out)
    invalid = []
    ok = batch_gate(names, results, revision, batch_id, out, evidence_files=evidence_files, invalid=invalid)
    ok &= engineering_checks(audit, active_suites, drift)
    gate = evaluate_gates(ok, audit, gate_mode=args.gate_mode, inventory_only=False)
    report = dict(task="TASK-006-03", revision=revision, batch_id=batch_id, tier=args.tier, gate_mode=args.gate_mode,
                  tier_plan=tplan, frozen_changes=drift, evidence_files=evidence_files, invalid_evidence=invalid,
                  host=f"{platform.node()} / {platform.platform()} / {platform.machine()}",
                  toolchain=dict(em=str(em), ninja=str(ninja), config=env["EM_CONFIG"]),
                  results=results, ledger=audit,
                  engineering_regression_gate=gate["engineering_regression_gate"],
                  product_release_gate=gate["product_release_gate"],
                  gates=gate, exit_code=gate["exit_code"],
                  local_regression="pass" if ok else "fail",
                  status=gate["product_release_gate"])
    save(out / "budget_audit.json", report)
    (out / "budget_audit.md").write_text(markdown(report), encoding="utf-8")
    if ok:
        try:
            if args.prune_unreferenced:
                report["archive_pruned"] = prune_unreferenced_artifacts(out, report)
            readback = verify_archive_readback(out)
            report["archive_readback"] = dict(ok=True, **readback)
        except (OSError, KeyError, TypeError, ValueError, AttributeError, IndexError, ET.ParseError) as error:
            ok = False
            gate = evaluate_gates(False, audit, gate_mode=args.gate_mode, inventory_only=False)
            report.update(
                archive_readback=dict(ok=False, error=f"{type(error).__name__}: {error}"),
                engineering_regression_gate=gate["engineering_regression_gate"],
                product_release_gate=gate["product_release_gate"],
                gates=gate, exit_code=gate["exit_code"],
                local_regression="fail", status=gate["product_release_gate"],
            )
        save(out / "budget_audit.json", report)
        (out / "budget_audit.md").write_text(markdown(report), encoding="utf-8")
    print(f"gate_mode={args.gate_mode} engineering_regression_gate={gate['engineering_regression_gate'].upper()} "
          f"product_release_gate={gate['product_release_gate'].upper()} "
          f"blockers={gate['release_blocker_count']} exit_code={gate['exit_code']} "
          f"local_regression={report['local_regression']} overall={report['status']}", out, flush=True)
    return gate["exit_code"]


if __name__ == "__main__":
    sys.exit(main())
