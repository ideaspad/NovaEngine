# JOIN-01..04 · 组合壳与中文交互

2026-12-15，Chrome 158.0.8127.108 Headless 在 Windows 10 x64、NVIDIA GeForce RTX 2070 上通过全部十档 WebGL2 回放。**C11、C21 和 C41 都在各自的单一 WASM 模块内完成脚本、UI、Foundation 和图形调用。** Chrome 的 GPU 标识为 `ANGLE (NVIDIA, NVIDIA GeForce RTX 2070 (0x00001F02) Direct3D11 vs_5_0 ps_5_0, D3D11)`。微信真机、基础库、WXWebAssembly 与渠道安装未验证。包体与冷启动另见[成本记录](../cost/evidence.md)。

## 复现与批次

工作目录为 `C:/AA/tools/GameEngine`，父仓库 HEAD 为 `339b0396f23a4b65b6634369a35c7524168d9f9b`，本地引擎含未跟踪文件。以下路径均相对于输出根目录 `C:/AA/.temp/NovaEngine/M0-WEBGL-COMBINED`。构建与浏览器的缓存、临时目录、剥离前链接图、压缩副本及原始 JSON 均保留在该目录。工具为 Python 3.11.0、psutil 6.0.0、Brotli 1.2.0、CMake 3.27.0-rc4、Ninja 1.13.2.git.kitware.jobserver-pipe-1、Emscripten 3.1.41-git `71634e036d20209a5d81c2b2171e145b44de1e12`、Node 26.8.1。使用 C 盘镜像和已有本地依赖，无下载。

一键重建并回放全部十档可使用下面的命令。输出目录必须为空。其余两项验证可将 `--joined` 指向该目录。

```powershell
$env:PATH = (($env:PATH -split ';') | Where-Object { $_ -and $_.Trim(' "') -notmatch '^F:' }) -join ';'
$env:NOVA_TOOLCHAIN_ROOT='C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
$env:EM_CONFIG="$env:NOVA_TOOLCHAIN_ROOT/emsdk/.emscripten"
$env:PYTHONDONTWRITEBYTECODE='1'
python -B probes/combined/verify.py --output C:/AA/.temp/NovaEngine/M0-WEBGL-COMBINED/rebuild
```

本次分步执行，三个可玩档先封存并验证 A，之后才创作 B，附加对照档完成后再校验全部匹配。两次实跑命令如下。

```powershell
python -B probes/combined/verify.py --prepared --active-only --output C:/AA/.temp/NovaEngine/M0-WEBGL-COMBINED/active
python -B probes/combined/verify.py --prepared --match C:/AA/.temp/NovaEngine/M0-WEBGL-COMBINED/active --output C:/AA/.temp/NovaEngine/M0-WEBGL-COMBINED/joined
```

- `--prepared` 读取此次分阶段调用 [build.py](build.py) 产生的 `initial/`。原始 CMake、Ninja、em++、离线写入器的精确命令、日志名、退出码按阶段见 `restore/`、`joined-ui/`、`joined-script/`、`objects/` 和 `initial/links/` 的 `commands.jsonl`。中间试跑的 C01 曾用既有归档，后续用本次源码构建的 RmlUi 重链。冗余 UI 构建在 `ui/` 中止，最终两份封存均使用 `joined-ui/librmlui.a`。初次 Chrome 调试端口文件短暂锁定留在 `trial-dyn/`，修正驱动后才封存。试跑数据不进入正式汇总。
- 复用 `probes/common/baseline.lock.json` 的版本约束。锁定无补丁 daScript `886801f9d006a878deb83de86f73f02545459338` 和 RmlUi 6.1 `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`。从 `C:/AA/.temp/NovaEngine/deps/` 以原有 restore、ui 和 script 的 CMake 入口构建归档。Nano 复用 `TASK-001-01/run-20261215/standalone_gen` 的两份 SHA-256 锁定生成输入。C30/C40 从原有 restore 写入器生成 wasm32 A 程序。C40 使用 `nova_das_isolated_oz`、`DAS_FUSION=0` 和 `-Oz`。各档最终链接统一 `-Oz`，上游库保留原探针配置。
- `active/seal.json` 的 SHA-256 为 `fd1bc7c99f41c14e0354849f922c84e9aeda052d5debcfa1d0ec57a4eb783621`，仅含 A。完整 `joined/seal.json` 的 SHA-256 为 `61f1da3861cd7be4b611b16e399019c541bed425c0ba56a1e51e08c597197812`。两份清单包含输入、对象、归档、所有发布文件及驱动摘要。`joined/matched.json` 逐字节核对先前的 14 个文件。`negative.json` 证明篡改 C11 胶水、混入不同依赖锁、缺失 C41 WASM 均拒绝。
- 自有 C++ 直接引用扫描通过，`audit/owned.log` 包含 Foundation 版本符号与实际调用。RmlUi 与 daScript 的供应商类型限定在私有桥，`audit/` 分别保留桥和 AOT 的反解符号。供应商内部可使用 STL。未声称整个混合产物不含 C++ 标准库。

## 一次真实交互

1. 加载原样复制的 `shells/minigame_wx/host_bridge.js`，将真实 DOM Canvas 提供给其 WebGL2 能力探测。Emscripten 的 GLES3/WebGL2 适配器取得同一个 Canvas 的 WebGL2 上下文。未模拟微信系统信息或渠道 API。浏览器记录 `hostApi=false` 和 `wxWasm=false`。
2. RmlUi 6.1 做文档布局、命中、点击事件及背景网格生成。沿用 UI 探针的字形度量，中文由浏览器 Canvas2D 按 RmlUi 布局栅格化后上传至同一个 WebGL2 表面。每帧核实 UI 至少两次几何绘制、前景像素与 64×64 精灵左右边界。`joined/C11/initialPng.png` 和 `feedbackPng.png` 为画布直接导出。五个 UI 档得分区域红通道指纹由 1558261423 变为 2481650740。
3. Chrome DevTools Protocol 发送触控，收到 `isTrusted=true` 的 touch 指针事件。按钮外点击命中 0，按钮命中 1，重放相同 ID 命中 0。下一消费步从 0 分、(360,640) 变为“得分 10”、(376,640)，动作与得分事件各 1。另开空白标签触发 hidden，阻断后台触点，切回原标签恢复，空步仍是 10 分，重开为 0 分和原坐标。无 UI 档只验证通用动作与精灵回读。
4. C11 用完整解释器动态编译 A。C21 用预生成静态 A，C31/C41 走原 reader 实际恢复 A，源码读取与编译入口计数都为 0。恢复包绑定摘要损坏时返回 -65，随后 A 仍可点击。各档比较共同点击轨迹，扩展胜负和[封存后换包](../new-game/evidence.md)只由动态档承担。
5. `joined/joined.json` 及每档的 `raw.json`、`requests.txt`、Chrome 日志和点击记录可复核。十档 GL 错误均为 0，UI 释放后存活几何均为 0，Foundation 实例缓冲区使用 320,000 B，释放后活动块、活动字节、无效及跨上下文释放均为 0。此计数仅覆盖 Foundation 分配器。

## 逐档实测字节

每格依次为原始、gzip 9、Brotli quality 11 / lgwin 22，单位 B。JS 列仅列该档生成的胶水，公共入口及业务文件见 `joined/sizes.json`。

| 档 | 实际运行内容 | WASM | JS |
| --- | --- | ---: | ---: |
| C00 | Foundation + WebGL2 | 15051 / 7382 / 6578 | 30928 / 8574 / 7807 |
| C01 | C00 + RmlUi | 947150 / 361693 / 274441 | 83746 / 22085 / 19714 |
| C10 | 源码解释器 | 15012960 / 2534180 / 1561517 | 113921 / 30250 / 26591 |
| C11 | 源码解释器 + RmlUi | 15900276 / 2872159 / 1812756 | 115713 / 30870 / 27083 |
| C20 | Nano | 87090 / 35954 / 30116 | 33792 / 9175 / 8334 |
| C21 | Nano + RmlUi | 1011780 / 388486 / 294256 | 86569 / 22694 / 20238 |
| C30 | 完整库恢复 | 12363276 / 1798241 / 1064921 | 115541 / 30326 / 26644 |
| C31 | 完整库恢复 + RmlUi | 13260158 / 2144808 / 1314429 | 117333 / 30942 / 27109 |
| C40 | 独立恢复 NoFusion-Oz | 4598837 / 850541 / 548049 | 115541 / 30328 / 26641 |
| C41 | 独立恢复 NoFusion-Oz + RmlUi | 5497916 / 1200620 / 800885 | 117332 / 30942 / 27078 |

## 仓库验证

在 GameEngine 目录执行 `python scripts/check_docs.py` 和 `python -B -m unittest discover -s scripts -p "test_*.py"`，分别通过 142 份文档检查与 43 项单测。
