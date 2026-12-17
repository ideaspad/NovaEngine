# TASK-003-01 · 离线着色器编译验证

> **当前范围**　固定图形样例为 Sprite、SDF 和 RmlUi，另保留通用变体与反例。当前预期 17 个模块和 15 份 ES 300。以下为范围调整前的历史批次。旧计数、摘要和签收仅对原批次有效，当前版本尚待完整复跑。

2026-12-15，SL-01 至 SL-05，关联 FR-003-01、TEST-003-01、E03、ADR-0008。工作目录 `C:/AA/tools/GameEngine`，上级 Git 基线 `339b0396f23a4b65b6634369a35c7524168d9f9b`，验证包含此目录下新增的工作树文件。仅覆盖离线编译和包校验。

## 复现

Windows 10 Pro x64 10.0.19045，Python 3.11.0。主编译器为 `C:/AA/.temp/NovaEngine/tools/slang-2026.24/bin/slangc.exe` 2026.24。其余工具位于 `C:/AA/.temp/NovaEngine/tools/vulkan-sdk-1.4.363.1/Bin`。spirv-val 报告 SPIRV-Tools v2026.4 v2026.4-0-gef96ed76，spirv-cross 报告 vulkan-sdk-1.4.363.0，glslangValidator 报告 11:16.6.0。工具身份包括这四个可执行文件和 slang-compiler.dll、spirv-cross-c-shared.dll 的 SHA-256，见报告 `toolchain.sha256`。

```powershell
$out = 'C:/AA/.temp/NovaEngine/TASK-003-01/shader-compiler-20261215'
New-Item -ItemType Directory -Force -Path $out
$env:TMP = $env:TEMP = $env:TMPDIR = $out
python -B tools/shader_compiler/verify.py --output C:/AA/.temp/NovaEngine/TASK-003-01/shader-compiler-20261215
python -B -m unittest discover -s tools/shader_compiler -p "test_*.py"
$env:PYTHONDONTWRITEBYTECODE = '1'
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

四项退出码均为 0。验证器覆盖 21 个模块、19 份 ES 300 和 12 次预期拒绝。工具测试 13 项通过，仓库脚本测试 43 项通过。运行日志位于上述输出目录的 `verify.log`、`tests.log`、`check_docs.log`、`scripts-tests.log`。本次报告为 `run-8eecv0ng/report.json`，每次复跑会另建目录并更新 `latest.json`。其中 `a/` 保留初始包，`b/` 保留依赖变更后的包，`checkout/` 用于修改副本。

## 工具入口和包约定

```powershell
python -B tools/shader_compiler/compile.py --output "$out/catalog" catalog
python -B tools/shader_compiler/compile.py --output "$out/single" build --shader-id sprite --source tools/shader_compiler/fixtures/sprite.slang --entry fragmentMain --stage fragment
python -B tools/shader_compiler/compile.py --output "$out/single" bind sprite 5780d1160fc314ef352558b2d860422b73bdae56f57cd3773ad1f747478af7d8 d095b18b47f4b5c09a1f003dda8647b1610a103ba42769dea001c1cf41859703
```

- `catalog` 替换索引，`build` 增量更新。可重复传入 `-D NAME=VALUE`、`--profile spirv13` 或 `--profile glsl_es300`。ES 目标保留中间 SPIR-V。GLSL 450 用显式文件输入选择，Slang 编译失败直接返回诊断。
- 索引为 `variant_index.json` 的 `variants[shaderId][variantKey]`。变体键覆盖入口、阶段、前端、宏、目标和表面类型。输入摘要再覆盖源路径、递归依赖摘要、工具身份与布局策略。记录中的 `cacheKey` 覆盖除自身外的全部记录字段，指向 `objects/<cacheKey>/` 下的 `module.spv`、可选 `module.es` 和 `reflection.json`。
- `nova_shader.compiler.load_variant` 复核记录标识、缓存键和所有文件摘要。传入 `root` 可复核当前依赖。`bind_variant` 还要求调用者提供预期反射摘要。一个包只允许单写者，同卷暂存，全部检查后才提升不可变对象并用 `os.replace` 切换索引。旧对象保留供先前读者使用。
- 反射按 `groups[0..3].entries` 和 binding 排序，visibility 位值为顶点 1、片元 2、计算 4。`flattenedSlot` 为组内序号。`pipeline_layout` 合并可见性并检查跨阶段一致性。`pipeline_remap` 对整个 ES 程序按槽位排序分配 UBO 与组合采样器单元。运行时应按块名和 uniform 名查询实际位置。

## 验收与反例

| 编号 | 实测通过 | 拒绝或保护 |
| --- | --- | --- |
| SL-01 | 仓库相对路径、递归本地 include、宏排序、等价路径与目标归一。入口、阶段、宏改变变体键 | 空入口和不存在的符号定位至 `sprite.slang:1:1`，无声明时以翻译单元起点为准。非法阶段和声明不符均定位至 `shared/draw.slang:6:10`。另测循环、缺失、越界 include 和易变宏 |
| SL-02 | sprite、sdf_text、rmlui 各走 Slang 与 GLSL 450 的顶点和片元。Slang 使用 spirv_1_3、column-major、O1，GLSL 使用 Vulkan 1.1。逐个检查 SPIR-V 1.3 头并运行 spirv-val。复制源码换根目录，逆序干净构建，全部文件路径及 SHA-256 一致 | `negative/broken.slang:3:12` 和已发布变体的 `shared/sprite_effect.slang:5:12` 名称错误均未改动包。另测 GLSL 语法错误和批次后项失败 |
| SL-03 | 顶点 vec3、vec2、vec4 按 location 在流 0 紧密排列，偏移 0、12、20 B，步长 36 B。Frame 为 96 B，矩阵偏移 0、步长 16，tint 数组偏移 64、步长 16。保留实际反射的 rowMajor。计算组 8×1×1，存储缓冲位于组 3，push 常量范围为偏移 16、大小 20 B | 同阶段 set=1 binding=2 冲突以及增量编译与保留阶段的 set=0 binding=0 块冲突均在发布前拒绝 |
| SL-04 | 每份 ES 运行 spirv-cross --es --version 300，核对 CLI 和库的翻译，库从资源 ID 取得采样器配对和精确字段大小。显式 highp float/int，块名 NovaBlock_0_0，采样器 novaTex_2_0_2_1。一图两采样器映射到 0、1。逐份以 glslangValidator 编译，匹配的八对基础阶段另以 -l -q 链接并核对块大小和采样器。顶点做一次深度转换，fbo 额外翻转 Y | GatherRed 要求 ESSL 310，单独 SPIR-V 可通过。计算及存储资源、push 常量请求 WebGL2 均明确失败 |
| SL-05 | 21 项原样复用全部命中。仅在副本中把 sprite_effect.slang 的 texel 改为 texel.bgra，4 个关联变体更新，17 个无关变体记录完全相同 | 依赖已变时按源校验拒绝，更新后旧反射摘要拒绝，新摘要接受。另测改写索引、SPIR-V、ES 和反射内容后加载及缓存命中校验 |

## SHA-256

完整清单见各包索引。文件树摘要按相对路径到文件 SHA-256 的映射排序后作规范 JSON 散列，编码 UTF-8，尾部一个 LF。

| 对象 | SHA-256 |
| --- | --- |
| 两次干净构建的索引 | `9cfb4ac720876f98a204b94f1bd23e13f916f1823f3e9be2edb39d17528c28e2` |
| 两次干净构建的文件树 | `6eee4e656e3ca819c038eb2bfd5be0b648615d1bc5255de5c028e335e1a5c0e0` |
| 变更后的索引 | `8d33488432da98e31b1a5342a071097dc34f678fd245e9138731042c76f90475` |
| sprite Slang 默认片元 SPIR-V | `7996af6c4daa795199ba6cf112e913681274d188df55e523ced4c7ea6d452d51` |
| 同一片元 ES 300 | `a90b6b836a8f7af42242b34460f373b372882620c5ff9a16710d3e8ca3499544` |
| 同一片元反射 | `d095b18b47f4b5c09a1f003dda8647b1610a103ba42769dea001c1cf41859703` |
| 变更后片元 SPIR-V | `5577e176d07e95dccc512150b4864d2ea4822378eae4a70577579579299e8be3` |
| 变更后片元 ES 300 | `c8d775c56f6c6a6165aa8b35287282b27302eac44e1a22b2a20d3907b4df6f48` |
| 变更后片元反射 | `ed1e32b1cabdb67738fd6fa8e2d4be93e1d220428d5eb995a024aabecf8a252c` |

## 边界

仅支持引号内的相对路径 include，保守收集条件分支里的依赖。固定样例使用分离纹理和采样器，ES 暂不降级描述符数组。SPIR-V 未规定主机顶点步长，紧密排列是本工具的布局策略。字节一致性在上述工具版本与相同源字节下验证。离线编译及链接未覆盖 C++ RHI 读取器、浏览器 WebGL2 驱动、真机渲染、矩阵实际上传或像素一致性。
