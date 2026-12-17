# Android Native OpenGL ES 3.0 + EGL RHI Backend Verification Evidence

- **Date**: 2026-12-15
- **Scope**:
  - `engine/platform/gles3/` (`nova_rhi_gles3`: Tier-0 `Gles3Device` deriving from `nova::rhi::DeviceBase`, real Android EGL + OpenGL ES 3.0 backend outside the RHI core)
  - `tests/rhi_gles3/` (`nova_rhi_gles3_tests`, `nova_rhi_gles3_android_probe.so`, `verify.py`)
- **Command**:
  ```powershell
  $env:NOVA_TOOLCHAIN_ROOT = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
  python -B tests/rhi_gles3/verify.py --output C:/AA/.temp/NovaEngine/RHI-GLES3/rhi-gles3-20261215
  ```
- **Environment**:
  - Host: Windows x64, MinGW GCC 15.1.0, Ninja 1.13.2
  - Android Cross-Toolchain: Android NDK `28.2.13676358` (`Android clang 19.0.1`), `ANDROID_PLATFORM=android-29`, ABIs `arm64-v8a` & `armeabi-v7a`
- **Results**: **`RESULT PASS 19/19`**
  - Zero-STL scan: `files=4 violations=0`
  - Standalone `gles3_device.hpp` compile (`-std=c++20 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -H`) on both MinGW `g++ 15.1.0` and Android NDK `clang++ 19.0.1 aarch64`: zero `<EGL/egl.h>`, `<GLES3/gl3.h>`, `<android/native_window.h>`, or `<windows.h>` leakage.
  - Windows contract suite (`nova_rhi_gles3_tests.exe`): `NOVA_RHI_GLES3_TESTS checks=87 failures=0 leaks=0` covering non-Android `UnsupportedPlatform` rejection, Tier-0/ETC2 caps, buffers/WriteBuffer/CopyBufferToBuffer, odd-row R8 `65x37` `GL_UNPACK_ALIGNMENT=1`, RGBA8 `CopyBufferToTexture` + `ReadTextureRGBA8TopLeft`, samplers, GLSL ES 300 negative/positive shader validation, 2-pass `CommandEncoder` replay with state-cache deduplication & `InvalidateStateCache()`, top-left->GL bottom-left viewport/scissor Y-flip, Android `ResizeSurface(1080,2400)->0x0->SuspendSurface->ResumeSurface(2400,1080)->Present`, and `EGL_CONTEXT_LOST` rejection.
  - Windows PE imports: `['kernel32.dll', 'msvcrt.dll']`.
  - Android NDK 28 `arm64-v8a`: `libnova_rhi_gles3_android_probe.so` (`3067320 B`), ELF `AArch64`, `NEEDED: ['libEGL.so', 'libGLESv3.so', 'libandroid.so', 'libc.so', 'libdl.so', 'liblog.so', 'libm.so']` (zero `libc++_shared`/`libstdc++`), all 14 EGL/GLES3 APIs bound, zero STL symbols.
  - Android NDK 28 `armeabi-v7a`: `libnova_rhi_gles3_android_probe.so` (`2493300 B`), ELF `ARM`, identical clean `NEEDED` list, all 14 EGL/GLES3 APIs bound, zero STL symbols.
- **Known Scope Limits / Gaps**:
  - Live hardware Android EGL/GLES3 pixel execution requires an attached Android device or emulator (`adb devices` currently empty); host behavioral verification exercises the contract driver path while Android dual-ABI `.so` probes verify full real EGL/GLES3 compilation and dynamic symbol linkage.
- **Artifacts**: `C:/AA/.temp/NovaEngine/RHI-GLES3/rhi-gles3-20261215/summary.json` and `logs/`.
