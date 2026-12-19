# NovaEngine 第三方软件与许可声明（Third-Party Notices）

本文件集中登记 NovaEngine 仓库中迁入、链接或作为离线构建工具链使用的全部第三方软件、锁定版本、上游来源、许可协议（SPDX）、许可文本校验摘要（SHA-256）及边界范围。

相关治理与边界规范：[第三方依赖与自有实现边界](docs/third-party.md) · [Foundation 与 Godot Core 迁移](docs/foundation.md) · [ADR-0012](docs/adr/0012-stl-boundary.md) · [ADR-0013](docs/adr/0013-godot-foundation.md)

---

## 总览表

| 组件 | 实测锁定版本 / 提交 | 许可协议（SPDX） | 使用范围与隔离边界 | 仓库集成与溯源位置 | 上游许可文件 SHA-256 |
| --- | --- | --- | --- | --- | --- |
| **Godot Engine**（Core 算法迁入） | `4.5.1-stable` (`f62fdbde15035c5576dad93e586201f4d41ef0cb`) | `MIT` | 源码算法迁入 `nova_foundation`（零 Godot Object/全局态、零 STL） | [MIGRATION.md](engine/foundation/upstream/MIGRATION.md) · [sources.json](engine/foundation/upstream/sources.json) · [LICENSE-Godot.txt](engine/foundation/upstream/LICENSE-Godot.txt) | `b0435e3b3e4e55238f05f4b306f30524a1b2e20147810d436eaa554fa6855c80` |
| **PCG32 算法来源** | Melissa O'Neill (2014), PCG32 XSH-RR | `Apache-2.0 OR MIT` | `nova_foundation` 确定性伪随机流独立重实现（经 Godot `core/math/random_pcg.h` 参照） | [pcg32.hpp](engine/foundation/math/pcg32.hpp) · [docs/foundation.md](docs/foundation.md) | 见 §1.1 独立归属声明 |
| **daScript (daslang)** | `0.6.6` (`886801f9d006a878deb83de86f73f02545459338`) | `BSD-3-Clause`（含 6 项核心子依赖，见 §2.1） | 私有链接于 `nova_dascript` 与 M0 脚本探针（含逐字节嵌入 `daslib/builtin.das`）；公共头零泄漏 | [baseline.lock.json](probes/common/baseline.lock.json) · [engine/modules/dascript/CMakeLists.txt](engine/modules/dascript/CMakeLists.txt) | `4b2a65f9504c526b1751a7b49f403bab7623f27b277c23f6aac3d3ea4872988f` |
| **RmlUi** | `6.1` (`58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`) | `MIT` | 私有链接于 `nova_ui`（禁用 FreeType/SVG/Lottie/Lua/Tracy/第三方容器）；公共头零泄漏 | [baseline.lock.json](probes/common/baseline.lock.json) · [engine/ui/CMakeLists.txt](engine/ui/CMakeLists.txt) | `a01dbb5d07f1517fed4b369eae2a37f6222a239f2b522ba76dc7da37c6f1e840` |
| **Vulkan Memory Allocator (VMA)** | `3.0.1` (`2022-05-26`) | `MIT` | 仅私有编译入 `nova_rhi_vulkan`（桌面/Android Vulkan 后端）；纯模拟与 WebGL2 零引用 | [vma.cpp](engine/rendering/rhi/backends/vulkan/vma.cpp) | `f1f08c883d4ae6368fddba50b5ba8aab8d80847c1f57b6736eeb27a8eca43ac5` |
| **Slang**（离线着色器前端） | `2026.24`（工具链锁定；M0 探针曾记 Vulkan SDK 内置 `2026.17-25-gc7954ebd1`） | `Apache-2.0 WITH LLVM-exception`（附第三方子声明，见 §5.1） | **仅限离线构建工具** `tools/shader_compiler`；`engine/`、`shells/` 零链接零包含 | [toolchain.py](tools/shader_compiler/nova_shader/toolchain.py) · [tools/shader_compiler/evidence.md](tools/shader_compiler/evidence.md) · [probes/shader/evidence.md](probes/shader/evidence.md) | `61f6d4d529404f6f8270c30bbe15d755157424cc83a1af563b4840adfd8b5466` |
| **Vulkan SDK 离线着色器工具与头** | `1.4.363.1`（`SPIRV-Tools v2026.4`、`SPIRV-Cross vulkan-sdk-1.4.363.0`、`glslangValidator 11:16.6.0`） | `Apache-2.0` / `MIT` / `BSD-3-Clause` | 离线着色器验证/转译工具链与 Vulkan C/C++ 头文件 | [toolchain.py](tools/shader_compiler/nova_shader/toolchain.py) · [tools/shader_compiler/evidence.md](tools/shader_compiler/evidence.md) | 随 Vulkan SDK 分发 |
| **PixiJS 测试纹理** | `279e1bbe570ed75f24371425715f4ec175f4f69f` | `MIT` | 资源烘焙和 WASM 预算测试使用 4 张 PNG | [UPSTREAM.json](tests/fixtures/pixijs/UPSTREAM.json) · [LICENSE](tests/fixtures/pixijs/LICENSE) | `5ce7447bc57f7349ffc48338782fbcabe613696e00712b20d66bc58e780f9473` |
| **Spine Runtimes (`spine-cpp`)**（可选角色扩展） | `4.2`（`0cc0803ea7003a51a1939b87262c8bedb4986494`，参考导出 `4.2.43`） | `LicenseRef-Esoteric-Spine-Runtimes-4.2`（商业专有运行时许可） | **默认关闭（`NOVA_ENABLE_SPINE=OFF` 零编译零链接零符号）**；启用且传入 `-DNOVA_SPINE_VENDOR_DIR` 时仅 `PRIVATE` 静态链接于 `nova_spine_bridge`（`engine/extension/spine/private/`），公共头零供应商类型与零 STL 泄漏 | [engine/extension/spine/CMakeLists.txt](engine/extension/spine/CMakeLists.txt) · [docs/architecture/presentation/spine.md](docs/architecture/presentation/spine.md) | `4f3df0da5f25a2375b88dec49bc1c6ba47c01f2dab338881499b6c6b0344b00d` |

> **导出清单提醒**：`nova_foundation` 迁自 Godot Engine，其真实许可为 **`MIT`**（而非 `Apache-2.0`）。任何包含 `nova_foundation`、`nova_dascript`、`nova_ui`、`nova_rhi_vulkan` 或可选启用的 `nova_spine_bridge`（`NOVA_SPINE_VENDOR_RUNTIME=1`）的二进制分发产物，均须随包提供对应版权、许可条件与免责声明。

---

## 1. Godot Engine（Foundation 算法迁入）

- **上游仓库**：`https://github.com/godotengine/godot`
- **锁定版本**：`4.5.1-stable`（commit `f62fdbde15035c5576dad93e586201f4d41ef0cb`）
- **许可协议**：`MIT`
- **本地许可副本**：[engine/foundation/upstream/LICENSE-Godot.txt](engine/foundation/upstream/LICENSE-Godot.txt)（SHA-256 `b0435e3b3e4e55238f05f4b306f30524a1b2e20147810d436eaa554fa6855c80`，与上游 `LICENSE.txt` 逐字节一致）
- **迁入范围与溯源**：详见 [engine/foundation/upstream/MIGRATION.md](engine/foundation/upstream/MIGRATION.md) 与 [engine/foundation/upstream/sources.json](engine/foundation/upstream/sources.json)，覆盖 `engine/foundation/` 下 16 个映射单元：
  - `memory/capacity.hpp`（源自 `core/typedefs.h` `nearest_power_of_2`）
  - `memory/allocator.hpp`、`memory/ownership.hpp`（源自 `core/templates/safe_refcount.h`、`core/os/memory.h`）
  - `memory/paged_pool.hpp`（源自 `core/templates/rid_owner.h`、`core/templates/paged_allocator.h`）
  - `sequence/queue.hpp`（源自 `core/templates/ring_buffer.h`）
  - `sequence/array.hpp`、`sequence/small_vector.hpp`（源自 `core/templates/local_vector.h`）
  - `sequence/span.hpp`（源自 `core/templates/span.h`）
  - `hash/flat_hash_map.hpp`（源自 `core/templates/hash_map.h`）
  - `text/utf8.hpp`、`text/string.hpp`、`text/string_view.hpp`、`text/string_name.hpp`（源自 `core/string/ustring.h`、`core/string/string_name.h`）
  - `math/vec2.hpp`、`math/rect2.hpp`、`math/transform2d.hpp`、`math/integer_math.hpp`、`math/pcg32.hpp`（源自 `core/math/vector2.h`、`core/math/rect2.h`、`core/math/random_pcg.h`）
- **本地修改说明**：所有迁入算法已重构为 Nova 显式分配器上下文（`AllocatorContext`）、无全局单例、零 STL、禁用 C++ 异常与显式溢出检查接口，详见 `MIGRATION.md` 对照表。

```text
Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md).
Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### 1.1 独立外部来源登记：PCG32（`engine/foundation/math/pcg32.hpp`）

- **算法与上游参考**：PCG Random Number Generation（PCG32 XSH-RR，64 位 LCG 乘数 `6364136223846793005`），原作者 Melissa O'Neill（2014），官网 `https://www.pcg-random.org/`；Godot 4.5.1-stable 的 `core/math/random_pcg.h` 封装了 `thirdparty/misc/pcg.h`。
- **上游参考许可**：`Apache-2.0 OR MIT`（Copyright 2014 Melissa O'Neill `<oneill@pcg-random.org>`）。
- **NovaEngine 归属与边界**：[engine/foundation/math/pcg32.hpp](engine/foundation/math/pcg32.hpp) 未直接引入 Godot 的 `thirdparty/` 目录或上游 C 源码，而是按 [docs/foundation.md](docs/foundation.md) 要求独立登记外部 PCG32 算法来源并编写了版本化（`kAlgorithmVersion = 1`）、支持状态快照与无偏拒绝采样的零 STL C++20 实现 `nova::Pcg32`。

---

## 2. daScript（daslang）

- **上游仓库**：`https://github.com/GaijinEntertainment/daScript.git`
- **锁定版本**：`0.6.6`，commit `886801f9d006a878deb83de86f73f02545459338`（登记于 [probes/common/baseline.lock.json](probes/common/baseline.lock.json)）
- **许可协议**：`BSD-3-Clause`
- **上游许可校验摘要**：`LICENSE` SHA-256 `4b2a65f9504c526b1751a7b49f403bab7623f27b277c23f6aac3d3ea4872988f`；`THIRD_PARTY_NOTICES.md` SHA-256 `b87df460349bd9661c36f8f2ab2deada5ea8328897f6916d9057181dbcef9657`
- **使用范围与隔离边界**：
  - 仅通过私有链接（`PRIVATE`）集成于 `nova_dascript`（[engine/modules/dascript/CMakeLists.txt](engine/modules/dascript/CMakeLists.txt)）及 M0 脚本/恢复探针，且构建期将 `daslib/builtin.das` 逐字节嵌入生成的 `nova_embedded_builtin_das.h`；
  - 公共头零 `daScript/` 包含与零 STL 泄漏；`DAS_LLVM_DISABLED=ON`，未启用/未链接上游可选模块（`dasHV`/OpenSSL、`dasLLAMA`、`dasStbImage`、`dastest`、`das-fmt` 等）。

```text
BSD 3-Clause License

Copyright (c) 2018-2026, Gaijin Games Kft.
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

3. Neither the name of the copyright holder nor the names of its
   contributors may be used to endorse or promote products derived from
   this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

### 2.1 daScript 核心内嵌子依赖（随 `libDaScript` / `libDaScriptNano` 编译或包含）

依据锁定提交 `886801f9` 的上游 `THIRD_PARTY_NOTICES.md` 与实际编译清单，以下 6 项核心子依赖随 daScript 运行时一同编入或包含（二进制分发须保留其版权与许可声明）：

| 子组件 | 上游路径与来源 | 许可协议（SPDX） | 版权声明 |
| --- | --- | --- | --- |
| **uriparser** | `3rdparty/uriparser` (`https://github.com/uriparser/uriparser`) | `BSD-3-Clause` | Copyright (C) 2007, Weijia Song; Copyright (C) 2007, Sebastian Pipping |
| **dag_noise** | `include/dag_noise` (Gaijin Entertainment) | `BSD-3-Clause` | Copyright (c) 2019, GaijinEntertainment |
| **vecmath** | `include/vecmath` (Gaijin Entertainment) | `BSD-3-Clause` | Copyright (c) 2019, GaijinEntertainment |
| **{fmt}** | `3rdparty/fmt` (`https://github.com/fmtlib/fmt`) | `MIT` | Copyright (c) 2012 - present, Victor Zverovich and {fmt} contributors |
| **fast_float** | `3rdparty/fast_float` (`https://github.com/fastfloat/fast_float`) | `MIT`（daScript 选定；上游三许可 `Apache-2.0 OR MIT OR BSL-1.0`） | Copyright (c) 2021 The fast_float authors |
| **Luau** (`luau_float2string.cpp`) | `src/misc/luau_float2string.cpp` (`https://github.com/luau-lang/luau`) | `MIT` | Copyright (c) 2019-2025 Roblox Corporation; Copyright (c) 1994-2019 Lua.org, PUC-Rio |

---

## 3. RmlUi

- **上游仓库**：`https://github.com/mikke89/RmlUi.git`
- **锁定版本**：`6.1`，commit `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`（登记于 [probes/common/baseline.lock.json](probes/common/baseline.lock.json)）
- **许可协议**：`MIT`
- **上游许可校验摘要**：`LICENSE.txt` SHA-256 `a01dbb5d07f1517fed4b369eae2a37f6222a239f2b522ba76dc7da37c6f1e840`
- **使用范围与裁剪边界**：
  - 仅以 `PRIVATE` 静态链接于 `nova_ui`（[engine/ui/CMakeLists.txt](engine/ui/CMakeLists.txt)）及 UI 探针；公开头零 `RmlUi/` 包含；
  - 强制配置 `RMLUI_FONT_ENGINE=none`、`RMLUI_SVG_PLUGIN=OFF`、`RMLUI_LOTTIE_PLUGIN=OFF`、`RMLUI_LUA_BINDINGS=OFF`、`RMLUI_TRACY_PROFILING=OFF`、`RMLUI_THIRDPARTY_CONTAINERS=OFF`、`RMLUI_CUSTOM_RTTI=ON`、`BUILD_SHARED_LIBS=OFF`，故未引入 FreeType、lunasvg、rlottie、Lua、Tracy 以及 RmlUi 内嵌的 `itlib` / `robin_hood` 容器。

```text
MIT License

Copyright (c) 2008-2014 CodePoint Ltd, Shift Technology Ltd, and contributors
Copyright (c) 2019-2025 The RmlUi Team, and contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

---

## 4. Vulkan Memory Allocator (VMA)

- **上游仓库**：`https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator`
- **实测版本**：`3.0.1`（`2022-05-26`）
- **许可协议**：`MIT`
- **实测文件摘要**：
  - `vk_mem_alloc.h` SHA-256 `087975b663fb5e5c0fd0ff9aac7f9fd5a0fada72f8d1f65b6bd8fcfd3a388359`
  - 随附 `LICENSE.txt` SHA-256 `f1f08c883d4ae6368fddba50b5ba8aab8d80847c1f57b6736eeb27a8eca43ac5`
- **使用范围**：通过 [engine/rendering/rhi/backends/vulkan/vma.cpp](engine/rendering/rhi/backends/vulkan/vma.cpp) 以 `VMA_IMPLEMENTATION` 私有编译入 `nova_rhi_vulkan`（当前未显式指定 `NOVA_VMA_INCLUDE` 时从锁定依赖中的 `Backends/RmlUi_Vulkan/vk_mem_alloc.h` 解析，后续迁移至独立 VMA 锁源）。WebGL2 后端、Null 后端及纯模拟壳零引用。

```text
MIT License

Copyright (c) 2017-2022 Advanced Micro Devices, Inc. All rights reserved.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

---

## 5. Slang（离线着色器编译工具链）

- **上游仓库**：`https://github.com/shader-slang/slang`
- **实测锁定版本**：`2026.24`（`tools/shader_compiler`，详见 [toolchain.py](tools/shader_compiler/nova_shader/toolchain.py) 与 [tools/shader_compiler/evidence.md](tools/shader_compiler/evidence.md)）；另记 M0 像素回读探针 [probes/shader/evidence.md](probes/shader/evidence.md) 使用 Vulkan SDK `1.4.363.1` 内置 `slangc 2026.17-25-gc7954ebd1`（后续统一收口至单一版本）。
- **许可协议**：`Apache-2.0 WITH LLVM-exception`
- **上游许可校验摘要**：`slang-2026.24/LICENSE` SHA-256 `61f6d4d529404f6f8270c30bbe15d755157424cc83a1af563b4840adfd8b5466`
- **运行期隔离边界**：Slang 仅作为离线编译期前端调用（`slangc.exe` / `slang-compiler.dll`），全仓库 `engine/`、`shells/` C++ 目标对 Slang 零链接、零头文件包含；编译产出的 SPIR-V / GLSL ES 300 字节码与源码受 LLVM Exception 保护。若未来随开发工具包再分发 `slangc` 二进制，须一并附带 Apache-2.0 全文、LLVM Exception 及下列 §5.1 第三方通知。

```text
SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    https://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.

LLVM Exceptions to the Apache 2.0 License

As an exception, if, as a result of your compiling your source code, portions
of this Software are embedded into an Object form of such source code, you
may redistribute such embedded portions in such Object form without complying
with the conditions of Sections 4(a), 4(b) and 4(d) of the License.

In addition, if you combine or link compiled forms of this Software with
software that is licensed under the GPLv2 ("Combined Software") and if a
court of competent jurisdiction determines that the patent provision (Section
3), the indemnity provision (Section 9) or other Section of the License
conflicts with the conditions of the GPLv2, you may retroactively and
prospectively choose to deem waived or otherwise exclude such Section(s) of
the License, but only in their entirety and only with respect to the Combined
Software.
```

### 5.1 Slang `2026.24` 发行包附带的补充许可与第三方通知

如再分发 Slang 离线工具链二进制，须保留其发行包内附的补充许可文件与 `third-party-notices/` 目录：

- **附加许可**：`LICENSES/LicenseRef-UOI-NCSA.txt`（University of Illinois/NCSA Open Source License）、`LICENSES/Unlicense.txt`（Public Domain / Unlicense）
- **内嵌组件通知**（`third-party-notices/`）：
  - `cmark` — BSD-2-Clause（Copyright (c) 2014, John MacFarlane）
  - `glslang` — BSD-3-Clause / Apache-2.0 / Khronos（见 `glslang-LICENSE.txt`）
  - `lz4` — BSD-2-Clause（Copyright (c) 2011-2020, Yann Collet）
  - `mimalloc` — MIT（Copyright (c) 2018-2025 Microsoft Corporation, Daan Leijen）
  - `miniz` — MIT（Copyright 2013-2014 RAD Game Tools and Valve Software; Copyright 2010-2014 Rich Geldreich and Tenacious Software LLC）
  - `spirv-tools` — Apache-2.0（Khronos Group）
  - `unordered_dense` — MIT（Copyright (c) 2022 Martin Leitner-Ankerl）

---

## 6. 引擎测试纹理

[资源烘焙测试](tests/data01_cook_runtime/verify.py)使用 `bunny.png`、`bunny_saturated.png` 和 `circle.png`。[WASM 预算测试](tests/wasm_budget_2d/CMakeLists.txt)使用 `star.png`。共四张 PNG，合计 6,570 字节。原始路径、授权与摘要见 [UPSTREAM.json](tests/fixtures/pixijs/UPSTREAM.json)，清单 SHA-256 为 `7678f2c1abe04a311932573aba83302b3c2322895342f9ec1ff02d592849013e`。

### 6.1 PixiJS

- **上游仓库**：`https://github.com/pixijs/pixijs`
- **锁定提交**：`279e1bbe570ed75f24371425715f4ec175f4f69f`
- **许可协议**：`MIT`
- **本地许可副本**：[tests/fixtures/pixijs/LICENSE](tests/fixtures/pixijs/LICENSE)（SHA-256 `5ce7447bc57f7349ffc48338782fbcabe613696e00712b20d66bc58e780f9473`，与上游 `LICENSE` 逐字节一致）

```text
The MIT License

Copyright (c) 2013-2023 Mathew Groves, Chad Engler

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

---

## 7. Esoteric Software Spine Runtimes (`spine-cpp`)

- **上游仓库**：`https://github.com/EsotericSoftware/spine-runtimes`（分支 `4.2`，子目录 `spine-cpp/spine-cpp/`）
- **实测锁定版本**：`4.2` 分支，commit `0cc0803ea7003a51a1939b87262c8bedb4986494`（2026-12-14，目标导出主次版本 `4.2`，参考导出器 `4.2.43`）
- **许可协议**：`LicenseRef-Esoteric-Spine-Runtimes-4.2`（商业专有运行时许可，非 OSI 宽松开源；详见 `https://esotericsoftware.com/spine-runtimes-license` 与 Spine Editor License 第 2 节 `https://esotericsoftware.com/spine-editor-license`）
- **上游许可校验摘要**：`LICENSE` SHA-256 `4f3df0da5f25a2375b88dec49bc1c6ba47c01f2dab338881499b6c6b0344b00d`
- **使用范围与隔离边界**：
  - 源码存于仓外锁定目录（不将第三方原版源码提交进 `engine/`），通过 `-DNOVA_ENABLE_SPINE=ON -DNOVA_SPINE_VENDOR_DIR=<locked-path>` 显式准入；
  - 默认构建（`NOVA_ENABLE_SPINE=OFF`）及纯模拟目标零源码编译、零静态库链接、零 Spine 符号；
  - 启用时编译为 `nova_spine_vendor_42`（关闭异常与 RTTI：`-fno-exceptions -fno-rtti` / `/GR- /EHs-c-`），仅以 `PRIVATE` 链接于 `nova_spine_bridge`（[engine/extension/spine/CMakeLists.txt](engine/extension/spine/CMakeLists.txt)），供应商头文件 `<spine/spine.h>` 严格隔离于 [spine_vendor_42_bridge.cpp](engine/extension/spine/private/spine_vendor_42_bridge.cpp)，对外公开头零供应商类型与零 STL 泄漏；
  - 并行求值通过按工作域独立解析 `spine::Atlas` + `spine::SkeletonData` 隔离 Spine 4.2 `Sequence::apply` 共享附件写冲突；
  - 商业再分发要求：任何启用 `NOVA_SPINE_VENDOR_RUNTIME=1` 并分发含 `spine-cpp` 的软件或引擎衍生产品须随包保留以下完整许可与版权声明，并遵守 Spine Editor License 第 2 节授权条件。

```text
Spine Runtimes License Agreement
Last updated April 5, 2025. Replaces all prior versions.

Copyright (c) 2013-2025, Esoteric Software LLC

Integration of the Spine Runtimes into software or otherwise creating
derivative works of the Spine Runtimes is permitted under the terms and
conditions of Section 2 of the Spine Editor License Agreement:
https://esotericsoftware.com/spine-editor-license

Otherwise, it is permitted to integrate the Spine Runtimes into software
or otherwise create derivative works of the Spine Runtimes (collectively,
"Products"), provided that each user of the Products must obtain their own
Spine Editor license and redistribution of the Products in any form must
include this license and copyright notice.

THE SPINE RUNTIMES ARE PROVIDED BY ESOTERIC SOFTWARE LLC "AS IS" AND ANY
EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL ESOTERIC SOFTWARE LLC BE LIABLE FOR ANY
DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES,
BUSINESS INTERRUPTION, OR LOSS OF USE, DATA, OR PROFITS) HOWEVER CAUSED AND
ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
THE SPINE RUNTIMES, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

---

## 8. 相关离线工具链与构建/测试环境声明

以下组件仅用于本机/CI 离线构建、着色器转译、资产导入或自动化回归验证，**不作为第三方源码编入 NovaEngine 核心运行库**（编译器运行库受各自官方运行时链接例外保护）：

| 工具 / SDK | 实测基线版本 | 许可协议（SPDX） | 用途与边界 |
| --- | --- | --- | --- |
| **Vulkan SDK**（LunarG / Khronos） | `1.4.363.1` | `Apache-2.0` / `MIT` / `BSD-3-Clause`（见 SDK `Licenses/LICENSE.txt`） | 提供 Vulkan C/C++ 头文件、验证层与离线工具：`spirv-val`（`SPIRV-Tools v2026.4`，Apache-2.0）、`spirv-cross` / `spirv-cross-c-shared`（`vulkan-sdk-1.4.363.0`，Apache-2.0 / MIT）、`glslangValidator`（`11:16.6.0`，BSD-3-Clause / Apache-2.0 / Khronos） |
| **MinGW-w64 / GCC (`w64devkit`)** | `GCC 15.1.0` | `GPL-3.0-or-later WITH GCC-exception-3.1` / `ZPL-2.1` | Windows x64 原生编译与链接工具链；产出目标受 GCC Runtime Library Exception 保护 |
| **Emscripten SDK (`emsdk`)** | `3.1.41` | `MIT` / `NCSA`（LLVM `Apache-2.0 WITH LLVM-exception`） | WebAssembly (`wasm32`) 离线编译与链接工具链 |
| **CMake** | `>= 3.22` | `BSD-3-Clause` | 离线构建系统生成器 |
| **Ninja** | 主机安装版 | `Apache-2.0` | 离线构建执行器 |
| **Python** | `3.11+` | `PSF-2.0` | 离线检查、构建、资产烘焙与回归脚本运行环境 |
| **Node.js** | `v26.8.1` | `MIT` | 离线 WebAssembly 无头回归与导入表审查宿主 |
| **Pillow (`PIL`)**（可选离线工具依赖） | 主机安装版 | `MIT-CMU` | 离线画面回读和图像对照验证；非引擎运行时依赖 |

---

## 9. 发布与合规核对要求

1. **随包声明**：对外发布任何包含 `nova_foundation`（MIT）、`nova_dascript`（BSD-3-Clause + §2.1 子依赖）、`nova_ui`（RmlUi MIT）、`nova_rhi_vulkan`（VMA MIT）或启用官方 Spine 扩展 `nova_spine_bridge`（Esoteric Spine Runtimes 4.2）的二进制产物时，必须在发布目录中随附本文件（或由打包器按已启用模块生成的完整 `THIRD_PARTY_NOTICES.txt`）。
2. **版本同步**：升级或替换任何上游依赖版本/提交时，须同步更新对应锁文件（`engine/foundation/upstream/sources.json`、`probes/common/baseline.lock.json` 等）及本文件中的版本、提交哈希与许可文件 SHA-256。
3. **离线边界**：禁止将 Slang、SPIRV-Tools、SPIRV-Cross、glslangValidator 或其他离线工具库链接进任何游戏运行库目标。
