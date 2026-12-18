# 独立回归用例

这两项来自 B-1217-R 的仓外复现。复用 [Runtime2D 仿真夹具](../../engine/runtime_2d/tests/arena_simulation.hpp)和 [WebGL2 日志解析器](../../engine/rendering/rhi/backends/webgl2/verify.py)，不会改写两个模块的原有实现或验收入口。

## WP-11 / G13 仿真回放

在已配置 Emscripten 和 Node 的 PowerShell 中从仓库根执行。本轮使用 Emscripten 3.1.56。独立目标无需链接脚本桥或 UI 库。

```powershell
$out = Join-Path $env:TEMP ("nova-replay-" + [guid]::NewGuid())
New-Item -ItemType Directory -Path $out | Out-Null
em++ -std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off -Iengine/runtime_2d -Iengine/foundation -Iengine/rendering -Iengine/rendering/rhi -Iengine/rendering/renderer_2d -Iengine/camera/2d -Iengine/input -Iengine/diagnostics -Iengine/scene tests/integration/arena_replay.cpp -sSTACK_SIZE=2097152 -sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -o "$out/arena.js"
node "$out/arena.js"
```

[回放程序](arena_replay.cpp)将同一驱动应用到两份相同的初始快照，检查脚本增量、切关、拾取后的随机状态和角色坐标。退出码 0 表示夹具回放一致，未覆盖完整游戏运行时与 GPU。

## WP-03 / G04 日志缺项

执行 `python -B -m unittest discover -s tests/integration -p "test_*.py"`。用合成日志验证 GL-15 的双采样器和 mip 像素、GL-18 的围栏字段，区分合法零值与缺失。未执行浏览器绘制。
