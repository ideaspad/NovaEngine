# P03 Official Esoteric Software Spine Runtimes (`spine-cpp` 4.2) 准入与锁定记录

> **当前准入状态：`ADMITTED_AND_MERGED_TO_THIRD_PARTY_NOTICES`（2026-12-18，已获用户明确商业准入授权并合并至仓库根目录 `THIRD_PARTY_NOTICES.md` §7）**

## 1. 仓外锁定供应商快照

- **上游仓库**：`https://github.com/EsotericSoftware/spine-runtimes`
- **分支**：`4.2`（仅稀疏检出 `LICENSE` 与 `spine-cpp/`）
- **锁定提交（40 位 SHA）**：`0cc0803ea7003a51a1939b87262c8bedb4986494`（2026-12-14，`[ts] Release 4.2.121`）
- **仓外锁定目录**：`C:\nv41sdk\vendor\spine-runtimes-4.2`（CMake 传入 `-DNOVA_ENABLE_SPINE=ON -DNOVA_SPINE_VENDOR_DIR=C:/nv41sdk/vendor/spine-runtimes-4.2`）
- **上游 `LICENSE` SHA-256**：`4f3df0da5f25a2375b88dec49bc1c6ba47c01f2dab338881499b6c6b0344b00d`
- **许可协议**：`LicenseRef-Esoteric-Spine-Runtimes-4.2`（Esoteric Software Spine Runtimes License Agreement, April 5, 2025 + Spine Editor License §2）

## 2. 隔离与合规边界

1. **仓内零第三方原版源码**：官方 `spine-cpp` 4.2 源码保留在仓外锁定路径，绝不提交至 git 跟踪的 `engine/`。
2. **默认关闭零符号**：`NOVA_ENABLE_SPINE=OFF`（默认）不编译也不链接 `nova_spine_vendor_42` 与 `nova_spine_bridge`，`.map` 与 `dumpbin /SYMBOLS`（`.exe` + 全量 `.obj`）核验 0 Spine 符号。
3. **严格私有桥隔离（ADR-0012）**：`<spine/spine.h>` 仅出现在 `engine/extension/spine/private/spine_vendor_42_bridge.cpp`，公共头 `engine/extension/spine/*.hpp` 零供应商头、零 STL 容器、零异常。
4. **无异常无 RTTI 构建**：`nova_spine_vendor_42` 使用 `/GR- /EHs-c-`（MSVC）或 `-fno-exceptions -fno-rtti`（Clang/GCC/Emscripten）编译，零 `throw`/`dynamic_cast`/`typeid`。
5. **两实例 `Sequence` 工作副本隔离**：每个工作域独立解析 `spine::Atlas` + `spine::SkeletonData` 副本，确保真实 `spine::Sequence::apply` 仅改写本工作域私有 `spine::RegionAttachment` / `spine::MeshAttachment`（通过实时指针地址标签证明零别名）。
6. **完整许可声明已合入**：仓库根目录 `THIRD_PARTY_NOTICES.md` 总览表、§7 与 §9 已按实填入锁定提交、SHA-256 与上游 `LICENSE` 全文。
