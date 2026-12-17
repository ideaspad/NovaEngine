# SWAP-01..04 · Chrome 158 WebGL2 同壳换包

2026-12-15，Windows 10 x64，Chrome 158.0.8127.108 Headless，ANGLE / NVIDIA GeForce RTX 2070 / D3D11。**C11 动态档同页 A → B → A 通过。C21 仅验证静态拒载。微信真机触控、基础库与驻留预算未验证。**

## 封存与作者顺序

输出根目录为 `C:/AA/.temp/NovaEngine/M0-WEBGL-COMBINED`。环境和封存命令见[组合记录](../combined/evidence.md)。本次使用 `active/shell` 的只含 A 的三个可玩档，输入是只读的。先完成封存与 A 回放，再在本任务内独立编写新脚本 [relay.das](relay.das)。由同一执行者完成，未安排第二作者盲测。

| 记录 | 实际值 |
| --- | --- |
| `active/seal.json` SHA-256 | `fd1bc7c99f41c14e0354849f922c84e9aeda052d5debcfa1d0ec57a4eb783621` |
| A 封存、B 最终源码写入、B 打包时间，Unix ns | 1797293378968847200 → 1797293477606524700 → 1797293479032094500 |
| A 解释器源码 SHA-256 | `14e00e898226f67b981455a7744c7bf0bda50dc7088927de6ecd5a690a3fb001` |
| B 脚本 SHA-256 | `2a99ceafa51292bf3b82580e99129c3c1b0629cdec0dcb352c8a10a419737a15` |
| B UI 清单 SHA-256 | `6e542acd16a38f9daf75cb0b5e565f56a866b279703cb4692b6b88af1b517d16` |
| 换包前后 14 文件清单 `before.json` 与 `after.json` 的 SHA-256 | `de0b0d970e0f103474552fc6419231ec1c91e631bfb907fab69b3aacfb95030e` |

```powershell
python -B probes/new-game/verify.py --joined C:/AA/.temp/NovaEngine/M0-WEBGL-COMBINED/active --output C:/AA/.temp/NovaEngine/M0-WEBGL-COMBINED/swap-2
```

初次输出 `swap/C11/raw.json` 保留 B 的 `else if` 语法错误。只修改 B 脚本后完整重跑至 `swap-2/`，以下数字均来自该次，不拼接初次结果。换新输出目录可重放。新建封存后的重放只核对打包顺序，不能重现首次创作时间。`timeline.json` 同时验证过期的打包时间被拒绝。只向原始加载器提供 `B.das` 和 `B.json` 两个数据文件，宿主没有 B 专用入口。

## 实测

用 `C11/requests.txt` 复核 HTML、play.js、WASM、胶水各加载一次。浏览器还核对模块对象、GL 对象和导航次数。脚本共用 `step_host_a` 绑定，C11 在候选程序编译并模拟成功后才切换，UI 文档和待处理点击重置。A 点击向右移动，四击过关，120 步超时失败。B 的按钮为“合拍”，两个不同消费步相隔 1–3 步才算一组，完成两组过关，48 步未完成失败。规则由 B 的 daScript 计算，HUD 内容取自 B 的数据清单。

| C11 轨迹 | 实际结果 |
| --- | --- |
| A 的 10、13 步 | 得分 10、20，x 为 376、392 |
| B 的 10、13、14 步 | 等待、奖励、再次等待，得分 0、25、25，x 为 360、344、344，仅一个奖励事件 |
| B 的 10、14、15 步 | 超窗后以 14 步为新起点，得分 0、0、25 |
| B 在 10 步同时点击两次 | 记录两个输入，仅首个生效，忽略数 1。14 步清除等待，恢复“节拍 0” |
| B 等待且另有排队点击时返回 A | 0 分、x=360、动作和事件均为 0。空步无动作，再点一次得 10 分、x=376。所有帧 y=640 |
| A 与 B 独立胜负 | A 胜局 40 分、x=424，败局 0 分。B 胜局 50 分、x=328，败局 0 分 |

- 在 A 已得 10 分时，翻转 B 载荷一个字节，摘要校验返回 -66。篡改绑定返回 -65。另向编译器注入非法语法返回 -11。三次拒绝都逐字段核对旧状态，随后 A 继续至 20、30、40 分。静态 Nano 用原有 `nova_select_program` 拒绝未知 ID，返回 -30，旧局再点击达到 20 分、x=392。测试面向本地受控内容，摘要校验不提供发布者认证。
- `swap-2/swap.json` 记录 C11 的 34 个画面检查点，C21 的 4 个检查点，均零 GL 错误、零 Foundation 残留。B 首次有效加载 14.770 ms。首次浏览器触控从请求 CDP 触控到“等待”像素回读后两次动画帧共 38.435 ms。它是浏览器合成触控，不是手机输入时延。
- C11 记录点的最大 WASM 线性容量 33,554,432 B、JS 已用堆 10,200,614 B。切换区间 4 个进程树工作集样本的最大和为 751,374,336 B，可能重复计共享页，也可能错过瞬时峰值。C21 的短暂拒绝窗口没有进程树样本，记为不可用。原始数据见两个档的 `raw.json` 和 `rss.json`。

## 2026-12-15 后续 C41 独立实验

核对 `C:/AA/.temp/NovaEngine/c41_swap_verifier_run/` 下的 `summary.json` 和 `chrome_run/requests.txt`，封存摘要与上文 active 一致。后续[恢复档实验](../../tests/c41_swap/evidence.md)使用独立页面和 `swap_driver.js`，加载封存的 `C41.js` 与 `C41.wasm` 各一次。四类无效包均拒载，另一个充能玩法 `B.nvprog`（32,976 B）切回 A 后再次触控得到 10 分。该结果证明 Chrome 的序列化程序切换能力。原始 C11 的 `relay.das` 双击规则、封存页面驱动和微信真机条件仍需分别核对。两个档位的[冷启成本](../cost/evidence.md)分别保留。
