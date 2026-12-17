# Android Native Vulkan Surface & Swapchain Host Verification Evidence

- **Date**: 2026-12-15
- **Scope**:
  - `engine/platform/vulkan_android/` (`nova_vulkan_android`: Tier-1 `AndroidVulkanSurface` implementing `nova::rhi::ISurface` with `VK_USE_PLATFORM_ANDROID_KHR` / `vkCreateAndroidSurfaceKHR` / `vkCreateSwapchainKHR` / pre-rotation / `OUT_OF_DATE` / `SuspendSurface` / `ResumeSurface` / `DEVICE_LOST`, strictly outside the RHI core)
  - `tests/vulkan_android/` (`nova_vulkan_android_tests`, `libnova_vulkan_android_probe.so`, `verify.py`)
- **Command**:
  ```powershell
  $env:NOVA_TOOLCHAIN_ROOT = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
  python -B tests/vulkan_android/verify.py --output C:/AA/.temp/NovaEngine/VULKAN-ANDROID/vulkan-android-20261215
  ```
- **Results**: **`RESULT PASS 19/19`**
  - Zero-STL scan: `files=4 violations=0`; standalone `android_vulkan_surface.hpp` passes on both MinGW `g++ 15.1.0` and Android NDK 28 `clang++ 19.0.1 aarch64` with zero Vulkan/OS header leakage.
  - Windows contract suite: `NOVA_VULKAN_ANDROID_TESTS checks=33 failures=0 leaks=0`, PE imports `['kernel32.dll', 'msvcrt.dll']`.
  - Android NDK 28 `arm64-v8a`: `libnova_vulkan_android_probe.so` (`1878208 B`), ELF `AArch64`, `NEEDED: ['libandroid.so', 'libc.so', 'libdl.so', 'liblog.so', 'libm.so', 'libvulkan.so']` (zero `libc++_shared`/`libstdc++`), all 10 Vulkan Android APIs bound, zero STL symbols.
  - Android NDK 28 `armeabi-v7a`: `libnova_vulkan_android_probe.so` (`1412808 B`), ELF `ARM`, identical clean `NEEDED` list, all 10 Vulkan Android APIs bound, zero STL symbols.
- **Known Scope Limits**: Live Android Vulkan swapchain execution awaits an attached physical Android device (`adb devices == 0`); dual-ABI NDK 28 `.so` linkage & host contract lifecycle are 100% verified.
- **Artifacts**: `C:/AA/.temp/NovaEngine/VULKAN-ANDROID/vulkan-android-20261215/summary.json` and `logs/`.
