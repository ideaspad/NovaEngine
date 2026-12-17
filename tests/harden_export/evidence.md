# Packaging Manifest & Ed25519 Negatives Hardening Evidence (`tests/harden_export/`)

## 2026-12-16 · Generic Runtime2D packaging fixture

The 25 active Web manifest fixtures use the generic test identity `com.novaengine.packaging` and the original public RFC 8032 test keys. The signed wrong-identity control retains its distinct identity. Each previous signed input was reproduced before updating the identity. Obsolete unused signatures were removed from `test_vectors.hpp`.

The isolated Emscripten build of `tests/harden_export` in `C:/AA/.temp/NovaEngine/cleanup-export-tests-20261216/hardened-wasm` used `--parallel 2`. Running `node harden_export_runner.js` passed all 695 checks with 14/14 allocations released. Python and WASM produced the same baseline manifest SHA-256 `54e2ce0548c02ce9078bee93d0efd48524b3b7a04b1c1bd79e0e24065bc4ca7a`. Web export of the generated `HardenProbe` fixture, strict license validation and Node capability and dynamic refusal checks passed. No compiled game, hardware or full sanitizer matrix was tested here.

## Historical evidence

> Historical run before the 2D scope change. Counts, digests and link maps require a fresh run before accepting the current build.


## 1. Scope & Write Boundary

- **Assigned slice**: `tests/harden_export/` — Packaging Manifest & Ed25519 Negatives (tampered byte, truncated sig, wrong key, downgrade, stripped closure).
- **Files created (strictly confined to `tests/harden_export/`)**:
  - `tests/harden_export/CMakeLists.txt`
  - `tests/harden_export/test_vectors.hpp`
  - `tests/harden_export/harden_export_runner.cpp`
  - `tests/harden_export/verify.py`
  - `tests/harden_export/evidence.md`
- **Zero modifications** to `engine/packaging/`, `tools/project_builder/`, or any directory outside `tests/harden_export/`.
- **Out-of-tree artifacts & logs**: `C:/AA/.temp/NovaEngine/unit-harden-15/` (`summary.json`, `logs/`, `build_native/`, `build_wasm/`, `build_wasm_undefined/`, `exports/`, `neg_cases/`).

## 2. Environment & Toolchain

- **OS**: Windows x64 (`pwsh`)
- **Native compiler**: `g++.EXE (GCC) 15.1.0` (`-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off`)
- **WASM compiler**: `emcc 3.1.41 (71634e036d20209a5d81c2b2171e145b44de1e12)` (Release `-O2` & UBSan `-O1 -fsanitize=undefined -fno-sanitize-recover=all`)
- **WASM runtime**: Node.js `v26.8.1`
- **Python**: Python 3.11+ (`python -B`)

## 3. Reproducible Verification Command

```sh
python -B tests/harden_export/verify.py --output C:/AA/.temp/NovaEngine/unit-harden-15
```

Independent reviewers can pass any isolated out-of-tree directory via `--output <dir>`.

## 4. Dual-Target C++ Runtime Results & Parity (ADR-0012 Zero-STL)

- **Static & Binary Purity**:
  - Source audit across `tests/harden_export/*.{cpp,hpp}` and `engine/packaging/*.{cpp,hpp}`: **0 STL violations** (ADR-0012).
  - `nm -C` / `llvm-nm -C` on `libnova_packaging.a`: **0 forbidden STL symbols**.
  - Link maps (`harden_export_runner.map`): **0 forbidden dependencies** (no Renderer/UI/Scene/OS/PAL/third-party).
  - Native Release PE imports (`objdump -p`): strictly `{kernel32.dll, msvcrt.dll}`.
  - WASM Release imports: strictly basic Emscripten/WASI fd runtime primitives.
- **Cross-Language Canonicalization Parity**:
  - C++ `CanonicalizeManifestForSigning` SHA-256 == Python `nova_builder.crypto.canonicalize_update_manifest` SHA-256:
    `af984072b600bc560133f5764aab3628e0cd761e43feca324d51826cfd48ac58`.

| Target | Build Flags | Checks | Failures | Foundation Allocs | Leaks | Runtime | Fingerprint |
| :--- | :--- | ---: | ---: | :---: | ---: | ---: | :--- |
| Windows x64 (`native`) | `g++ 15.1.0 -O2` | 674 | 0 | `14/14` | 0 | 3.20s | `d7b65f1c7de40557` |
| Emscripten wasm32 (`wasm`) | `em++ 3.1.41 -O2` | 674 | 0 | `14/14` | 0 | 3.48s | `d7b65f1c7de40557` |
| Emscripten wasm32 UBSan (`wasm_undefined`) | `em++ 3.1.41 -O1 -fsanitize=undefined` | 674 | 0 | `14/14` | 0 | 5.36s | `d7b65f1c7de40557` |

All 3 C++ targets produced byte-identical output and identical 64-bit fingerprint `d7b65f1c7de40557` with **0 Foundation memory leaks**.

## 5. Coverage Matrix (1,013 Total Checks: 674 C++ + 339 Python/CLI)

1. **Tampered Byte Negatives**:
   - C++: single-bit/byte flip sweeps across all 64 Ed25519 signature bytes (both standalone `Ed25519Verify` and full `VerifyContentUpdate`), all 32 public key bytes, message start/mid/end/truncate/extend, **every single one of the 23 signable `UpdateManifest` fields** post-signing (`InvalidSignature`), payload checksum/size/count mismatches at exact `failingItemIndex`, and `CanonicalizeManifestForSigning` buffer capacity boundaries (`nullptr`, `0`, `exactLen - 1`, `exactLen`, overflow `itemCount`).
   - Python/CLI: all 64 signature byte flips, all 32 public key byte flips, message tamper/truncate/extend; exported package artifact byte flip (`Artifact SHA-256 mismatch`), truncated artifact (`Artifact size mismatch`), deleted artifact (`Missing artifact on disk`), post-signing manifest field tampering (`buildId`, `projectName`, `engineABI`, `shellDigest`, `logicContentDigest`, `derivedDigest`), and `signatureHex` flips.
2. **Truncated & Malformed Signature Negatives**:
   - C++: zero-padded truncated Ed25519 signatures at lengths `0, 1, 16, 31, 32, 33, 48, 63`; `ParseHexBytes` rejects lengths `0, 1, 2, 62, 63, 64, 126, 127, 129, 130`, `nullptr`, and non-hex characters; non-canonical scalar malleability (`S + L`, `S == L`, `S == L + 1`, `S == 0xff..ff`) rejected.
   - Python/CLI: `ed25519_verify` rejects signature lengths `0, 1, 16, 31, 32, 33, 48, 63, 65, 96, 128`, public key lengths `0, 1, 16, 31, 33, 64`, and non-canonical `S >= L`; `validate_manifest` rejects truncated/oversized `signatureHex` (`2, 64, 126, 130` chars), odd-length (`127`) & non-hex (`zz..`), malleable `S + L`, and stripped empty `signatureHex` (`signatureVerified=false` + `missing_release_signing` blocker in release checklist).
3. **Wrong Key, Key Rotation & Revocation Negatives**:
   - C++: cross-key verification across RFC 8032 keys 1/2/3, off-curve public key rejection, `ReleaseKeyRing` capacity/zero/duplicate/revocation boundaries (`16` keys, `32` revoked digests), manifest signed by key 1 claiming `keyId=2` (`InvalidSignature`) or `keyId=999/0` (`UnknownKey`), key 1 revocation -> rotation to key 2, and revocation via `logicContentDigest` & `derivedDigest` (`RevokedContent`).
   - Python/CLI: `publicKeyHex` swapped with key 2, 1-bit flipped key 1, off-curve point, truncated 31-byte key, and `y >= p` (`0xff..ff`) — all rejected cleanly without uncaught exceptions; secret signing seed verified absent from manifests and all `.build_stages` logs.
4. **Anti-Downgrade, Monotonic Floor & Compatibility Negatives**:
   - C++: exact `securityVersion` floor boundary (`4 == 4` accepted, `4 < 5` rejected as `SecurityVersionDowngrade`), candidate manifest cannot lower `minSecurityVersionFloor` (`floor=2` keeps `effectiveMinSecurityVersion=5`), monotonic `TrustedMinSecurityVersion` in `PairedUpdateCoordinator` blocks higher-`contentVersion`/lower-`securityVersion` update even when caller supplies stale `minSecurityVersion=1`, boot-crash recovery refuses rollback to downgraded prior version (`RepairRequired`), corrupted/empty dual-slot vouchers enter `RepairRequired`, plus all 8 signed compatibility mismatches (`GameId`, `Channel`, `Platform`, `Abi`, `EngineAbi`, `SchemaHash`, `FeatureHash`, `MinRuntime`).
   - Python/CLI: `enableJit=True` rejected by policy (`jit_forbidden_by_policy`), tampered iOS `jitAllowed=true`, tampered static profile `dynamicScriptAllowed`/`scriptProfile`, Douyin `reusesWeChatConclusions=true` (`DOUYIN_POLICY_ERROR`), Android ABI downgrade/swap/non-ELF `.so` (`ANDROID_ABI_ERROR`), and exhaustive 256-state C++ `EvaluateReleaseGate` truth table.
5. **Stripped Closure & Spoofed Executable Negatives**:
   - C++: `DefaultAllowedRepresentations` verified across all 6 profiles x platforms (iOS strips all dynamic reps across every profile; static/mobile/headless profiles strip dynamic reps), forged `allowedRepresentationsMask` blocked by policy intersection, hidden `ExecutableLogic` item inside `DataContent` manifest rejected at `failingItemIndex=1`, spoofed `.wasm` extension rejected at `failingItemIndex=1`, and all 6 signed spoofed-magic `DataContent` payloads (PE `MZ`, WASM `\0asm`, Mach-O, Shebang `#!`, `NVBC`, JS `eval(`) plus `DetectExecutableMagic` edge sweep rejected with exact `ExecutableMagicKind`.
   - Python/CLI: stripped components without `StripPolicy` across `release-2d-minigame-static` and the offline profile, invalid `stripPolicy` action (`"ignore"`) rejected, contradictory feature switches, forbidden/transitive/conflicting `extraModules`, empty target x profile intersections (4 pairs), development-only symbols and flags in `capabilityTable` (`DEV_TOOL_LEAK`), subpackage closure negatives (missing `bootstrap`, `bootstrap -> level_01` implicit dependency, WeChat `game.js` `verifyBootstrapClosure` & `loadSubpackageAtomic` corruption preservation), and atomic mid-stage failure cleanup (`03_freeze_ids`, `05_plan_generate`, `07_assemble_sign`).

## 6. Known Gaps / Notes

- Native Windows ASan/UBSan is unavailable in the bundled MinGW `w64devkit` toolchain (`libubsan`/`libasan` absent); sanitizer coverage is executed live on Emscripten wasm32 UBSan (`wasm_undefined`, 674/674 checks PASS, 0 UB traps, fingerprint identical to native).
- Physical mobile/minigame device execution remains external and is explicitly represented as `uncertified` / `blocked_missing_external_device` rather than extrapolated.
