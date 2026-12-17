# P0-5 Web 2D WASM 包体与功能验证

## 当前负载

[测试程序](budget_app.cpp) 直接调用 [Runtime2D](../../engine/runtime_2d) 的渲染器和 VFX 输出适配器，使用 WebGL2、RmlUi 中文界面、固定步长时钟、粒子与拖尾。两档使用同一份[星形纹理](../fixtures/pixijs/star.png)。CMake 校验文件摘要并将 PNG 字节嵌入两份 WASM，由引擎解码。验证站点随附 [PixiJS 许可](../fixtures/pixijs/LICENSE)。

两档使用同一套测试输入和独立脚本规则。A 档使用 Nano AOT，B 档加载离线生成的 `A.nvprog`，支持热切换到 `B.nvprog`。这项测试衡量渲染与脚本组合的开销。正式导出包的大小、工程完整启动和移动浏览器仍需分别验证。

## 验收条件

- [验证脚本](verify.py) 对两档的 WASM 和首屏加载文件分别检查 **1,200,000 B** 上限。每个文件单独使用 Brotli `quality=11`、`lgwin=22` 压缩并验证解压结果。首屏统计包括 WASM、生成的 JavaScript、`host_runtime.js` 和 `host.html`。B 档另计 `A.nvprog`。换包和负例文件按需加载。
- 检查 ADR-0012、自有公共头独立编译、脚本依赖版本和链接图中的禁用符号。运行时脚本编译次数和源码读取次数必须为零。
- [Chrome 回归](chrome_verify.mjs) 检查 WebGL2、精灵实例化与网格绘制、中文标题与字形、按钮去重、VFX、脚本异常后的状态、重新开始和资源释放。B 档还会拒绝四种损坏包，继续执行原规则，再切换规则。
- 两档使用规则 A 时，第 12 和第 16 个逻辑步的状态校验值必须一致。初始、运行和重新开始三次 GPU 像素回读的 SHA-256 也须逐帧一致。

## 复现

在 GameEngine 根目录运行，输出到仓库外的独立目录。使用 Python 3.11+、Brotli、CMake、Ninja 和 Emscripten。工具链路径可用 `NOVA_TOOLCHAIN_ROOT` 指定。依赖目录、版本和摘要见 [verify.py](verify.py)。

```powershell
python -B tests/wasm_budget_2d/verify.py --core-only --output C:/AA/.temp/NovaEngine/wasm_budget_2d/core-check
python -B tests/wasm_budget_2d/verify.py --output C:/AA/.temp/NovaEngine/wasm_budget_2d/runtime2d
python -B tests/wasm_budget_2d/verify.py --lto --output C:/AA/.temp/NovaEngine/wasm_budget_2d/runtime2d-lto
```

第一条仅编译共享 C++ 对象，不生成包体报告。后两条执行完整验证，需准备锁定的 daScript 0.6.6、RmlUi 6.1、宿主生成器、WASM 归档、Node.js 和 Chrome。参数 `--skip-chrome` 可单独检查构建、大小和符号。核对本轮退出码、`logs`、`summary.json` 和两档 Chrome 报告后再判断是否通过。

## 2026-12-16 迁移复核

ADR-0012 检查、公共头独立编译和 Emscripten 的 `nova_budget_core_obj` 两个编译单元通过。完整验证停在依赖检查。当前 `nova_daslang_host.exe` 摘要与锁定值不符，同时缺少 `libnova_das_isolated_oz.a`、`libnova_das_full.a` 和 `libnova_das_uriparser.a`。需恢复匹配的生成器与归档后复跑。当前负载尚无链接后的包体或浏览器验收结果。

## 迁移前的对照数据

历史完整解释器 WASM 原始大小为 22,047,712 B，Brotli 后为 2,005,863 B，单文件超出预算 805,863 B。下表保留旧负载数据供追溯，单位为字节。渲染器、纹理和首屏统计项已变化，表内结果不能用于当前验收。

| 脚本档位 | 编译选项 | WASM 原始 | WASM Brotli | 旧首屏 Brotli |
| --- | --- | ---: | ---: | ---: |
| A | `-Oz` | 1,027,580 | 345,636 | 373,889 |
| A | `-Oz -flto` | 1,001,867 | 337,679 | 365,831 |
| B | `-Oz` | 5,538,007 | 850,317 | 924,423 |
| B | `-Oz -flto` | 5,515,117 | 844,377 | 918,419 |
