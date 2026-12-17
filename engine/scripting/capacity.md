# ScriptGroup 容量与迁移

沿用 VM-03、VM-04 的单世界单资产组。第一次成功 Load 以 SceneWorld 的实体容量分别限制实例总数和信号连接总数。默认世界仍为 256，显式容量由 WorldManager::Create 指定。两项预算独立，信号扇出每条计一次，实例槽号与实体索引没有对应关系。

使用世界分配器一次预留两张表，按需构造槽位。组内不搬迁已绑定实例，Detach 后旧 Slot 的代次失效。分配器须覆盖组的生命周期，停止世界后仍可析构组。重载按已使用槽数单独预留迁移草稿，最后一个绑定校验失败或内存不足时保留旧程序、状态和信号。

调用方仍使用原有构造和绑定接口。ScriptGroup 对象布局已改变，需重编 C++ 消费者。旧的存档字段和脚本快照不变。小世界不再获得额外的默认槽，超出配额显式返回 OutOfCapacity。大世界所需预留字节随实体容量和脚本组数线性增加。

## 单独复测

在已生成的根工程构建目录执行 `cmake --build . --target nova_script_capacity_tests`。原生 Windows 可运行 `engine/scripting/nova_script_capacity_tests.exe`。需要 `NOVA_BUILD_HEADLESS` 和 `NOVA_BUILD_SCRIPT_CAPACITY_TESTS` 开启。

[回归用例](tests/test_capacity.cpp) 分别用 2 和 513 个实体填满实例表与信号表，检查额外申请、越界索引、末槽派发、重复订阅、首槽解绑后的稀疏迁移、回滚、代次复用、世界停止和分配失败重试。测试允许 C99 Mock 按相同字段布局替换上下文，仅验证 ScriptGroup 的调度与事务边界。真实 daScript 和多宿主行为需另验。
