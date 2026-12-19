# 端到端内容生产管线集成验证证据（`tests/e2e_asset_bake/`）

**2026-12-18 R32 独立复测通过。** 以 `7a737b2` 上的 R32 冻结树为输入，在仓外副本修正测试工程后重跑 Stage 2–5。运行组保留 G1、G2、G3、G5。更新包首项为精灵着色器反射 JSON，运行时使用两份 2D 着色器产物验证挂载、回滚与过期回调。内部测试描述符 NE2E 版本为 2，旧夹具须重新生成。

- Stage 2–3 编译 5 个 Slang 模块并验证 SPIR-V 1.3、ES 300 和绑定。8 份资产增量与冷烘焙结果一致，末步失败回滚，循环依赖遭拒。
- Stage 4 模板包保留项目自定义着色器通道。编译 Web Runtime2D 包使用内置布局和合法的 `nova_e2ebake` 标识。两种包均签名并通过验证，编译包通过 Node WASM 冒烟。旧标识 `com.novaengine.e2ebake` 和自定义 `shaderPasses` 在编译 Web 路径分别触发 `invalid_project_config` 与 `shader_coverage`，均未发布输出。
- Stage 5 普通、UBSan 和 ASan 三档各完成 36,487 项检查，零泄漏，指纹均为 `bc9749f53c628e7d`。加上 Python 管线 164 项，共 109,625 项。此项覆盖 Node 与 C++ 载入器，真机、浏览器长稳及正式发布另验。

复测使用 Windows、Emscripten 3.1.41、Node 26.13.0、隔离的 `EM_CACHE`、已锁定的 daScript 依赖、Slang 与 Vulkan SDK。配置 `NOVA_SLANGC` 和 `VULKAN_SDK` 后运行 `python -B tests/e2e_asset_bake/verify.py --output <仓外新目录>`。仓外证据 `r32-content/asset2/summary.json` 的 SHA-256 为 `3a135cb37802cec6cbdcf0e6ad39145ca5939e0cd639be82a18a3ab5209c7505`。原始失败输入及输出保存在同级 `a`、`b`、`asset1`。
