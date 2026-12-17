# M3 实施任务

[功能与技术章节](../coverage.md) · [工作包索引](../../docs/TASKS.md) · [执行规则](../../docs/engineering/WORK.md)

**INPUT** 输入采集（[TASK-004-01](../004-m3/tasks.md)） · **ROUTE** 输入路由（[TASK-004-01](../004-m3/tasks.md)） · **WIN** 桌面开发壳（[TASK-004-01](../004-m3/tasks.md)） · **WEB** 浏览器壳（[TASK-004-01](../004-m3/tasks.md)） · **PLAY** 项目玩法与回放（[TASK-004-01](../004-m3/tasks.md)） · **UI** 文档与上下文（[TASK-004-02](../004-m3/tasks.md)） · **GEOM** 界面渲染桥（[TASK-004-02](../004-m3/tasks.md)） · **FONT** 字形桥（[TASK-004-02](../004-m3/tasks.md)） · **MODEL** 数据与事件桥（[TASK-004-02](../004-m3/tasks.md)） · **HUD** 中文界面回归（[TASK-004-02](../004-m3/tasks.md)） · **ASSET** 运行时资产（[TASK-004-03](../004-m3/tasks.md)） · **HYD** 异步水合（[TASK-004-03](../004-m3/tasks.md)） · **BUNDLE** 本地内容包（[TASK-004-03](../004-m3/tasks.md)） · **CROSS** Native 对照与 Web 换包（[TASK-004-04](../004-m3/tasks.md)） · **DEVICE** 设备基线（[TASK-004-05](../004-m3/tasks.md)）

前置列补充所属工作包的依赖。量级为初估，工期与证据分开核对。每项同时执行所属 TEST 的适用断言。

> 下表保留原批次的调度状态。标注重验的行仍需当前工程的实测记录，历史 Done 仅供追溯。当前 Web 方案按[迁移规划](../retired-0020.md)解释范围及前置关系。旧平台与动画条目仅留档。

| 子项 | 交付 | 前置 | 验收操作与预期 | 反例与恢复 | 量级 | 独占条件 | 状态 | 负责人 | 证据 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| INPUT-01 | 标准化宿主事件 | TASK-003-03,TASK-002-05 | 键鼠触屏统一携带序号 | 旧设备消息拒绝 | 2 | - | Done | Codex | [输入采集与路由双端实测](../../engine/input/evidence.md) |
| INPUT-02 | 限制原始事件队列 | INPUT-01 | 只合并高频移动 | 溢出触发重同步且不留卡键 | 2 | - | Done | Codex | [输入采集与路由双端实测](../../engine/input/evidence.md) |
| INPUT-03 | 加载动作映射 | INPUT-02 | 同动作跨设备复用 | 重复绑定冲突可定位 | 2 | - | Done | Codex | [输入采集与路由双端实测](../../engine/input/evidence.md) |
| INPUT-04 | 固定处理器顺序 | INPUT-03 | 轴值校准与滞回可回放 | 非法区间拒绝 | 2 | - | Done | Codex | [输入采集与路由双端实测](../../engine/input/evidence.md) |
| INPUT-05 | 管理输入上下文 | INPUT-04 | 模态只拦截指定动作 | 弹栈不产生新按下 | 2 | - | Done | Codex | [输入采集与路由双端实测](../../engine/input/evidence.md) |
| ROUTE-01 | 实现指针捕获 | INPUT-05 | 拖出控件仍归原目标 | 失焦取消并清空捕获 | 2 | - | Done | Codex | [输入采集与路由双端实测](../../engine/input/evidence.md) |
| ROUTE-02 | 分配目标步 | ROUTE-01 | 相同事件序列只消费一次 | 零步帧不吞键 | 2 | - | Done | Codex | [输入采集与路由双端实测](../../engine/input/evidence.md) |
| ROUTE-03 | 区分原始与逻辑回放 | ROUTE-02 | 回放与真实操作轨迹可比 | 同轮禁止双重注入 | 2 | - | Done | Codex | [输入采集与路由双端实测](../../engine/input/evidence.md) |
| ROUTE-04 | 识别触控与手柄操作 | ROUTE-03 | 两指独立切换且手柄可重绑 | 断连取消旧动作 | 2 | - | Done | Codex | [输入采集与路由双端实测](../../engine/input/evidence.md) |
| WIN-01 | 接入桌面表面与事件泵 | TASK-003-02 | 可调整窗口并退出 | 零面积时停止呈现 | 3 | - | Done | DSH | [历史开发壳已退役](../../docs/adr/0021-drop-native-windows.md) |
| WIN-02 | 接入本地资源域 | WIN-01 | 加载同一示例清单 | 缺文件返回结构化错误 | 2 | - | Done | DSH | [历史开发壳已退役](../../docs/adr/0021-drop-native-windows.md) |
| WIN-03 | 处理焦点变化 | WIN-02 | 切回后首步可控 | 失焦按键不继承 | 2 | - | Done | DSH | [历史开发壳已退役](../../docs/adr/0021-drop-native-windows.md) |
| WEB-01 | 驱动浏览器动画帧 | TASK-003-02 | 同输入可复现权威步 | 隐藏页恢复不突进 | 3 | - | Done | DSH | [Web浏览器壳Chrome实测](../../shells/web/evidence.md) |
| WEB-02 | 维护线性内存视图 | WEB-01 | 增长与重入后按当前缓冲读取 | 过期回调只释放 | 2 | - | Done | DSH | [Web浏览器壳Chrome实测](../../shells/web/evidence.md) |
| WEB-03 | 适配画布缩放与指针 | WEB-02 | 高DPI下命中一致 | 旋转中旧按压失效 | 2 | - | Done | DSH | [Web浏览器壳Chrome实测](../../shells/web/evidence.md) |
| MINI-01 | 接入微信入口和能力表 | TASK-003-02 | 记录真实宿主能力 | 缺图形能力显式失败 | 3 | - | Done | DSH+Codex | [原小游戏适配实测（已按 ADR-0020 退场归档）](../retired-0020.md) |
| MINI-02 | 适配分包资源读取 | MINI-01 | 首包读完后可访问分包 | 异步失败重试不重复提交 | 2 | - | Done | DSH+Codex | [原小游戏分包实测（已按 ADR-0020 退场归档）](../retired-0020.md) |
| MINI-03 | 浏览器适配层前后台与触控 | MINI-02 | 切回首帧可交互 | 取消事件不重复得分 | 2 | - | Done | Codex | [原小游戏触控实测（已按 ADR-0020 退场归档）](../retired-0020.md) |
| PLAY-01 | 初始化项目世界 | ROUTE-04,WIN-03,WEB-03 | 按工程清单和固定种子重建初始局面 | 重开不复用旧票据 | 2 | - | Done | Codex | 历史交付，[回放工程已退役](plan.md)，缺当前证据 |
| PLAY-02 | 固定步处理输入 | PLAY-01 | 按输入序号在指定模拟步提交操作 | 零步帧和重复边沿不多执行 | 2 | - | Done | Codex | 历史交付，[回放工程已退役](plan.md)，缺当前证据 |
| PLAY-03 | 判定项目动作 | PLAY-02 | 同时触发的互斥动作只生效一次 | 非法动作不消耗回合或随机流 | 2 | - | Done | Codex | 历史交付，[回放工程已退役](plan.md)，缺当前证据 |
| PLAY-04 | 结算与胜负 | PLAY-03 | 一次有效操作只结算一次，终局结果可核对 | 终局不重复结算 | 2 | - | Done | Codex | 历史交付，[回放工程已退役](plan.md)，缺当前证据 |
| PLAY-05 | 暂停恢复和重开 | PLAY-04 | 重置局面、进度与随机流 | 恢复时不重放旧按压，重开后旧局事件无效 | 2 | - | Done | Codex | 历史交付，[回放工程已退役](plan.md)，缺当前证据 |
| PLAY-06 | 跨环境回放 | PLAY-05,WEB-03,WIN-03 | 对照桌面和移动 Web，另列本机与无头回放的严格子集 | 显示帧分组变化时定位首个事件字节差异 | 3 | - | Done | Codex | 历史交付，[回放工程已退役](plan.md)，缺当前证据 |
| UI-01 | 初始化RmlUi上下文 | TASK-001-02 | 按视口创建销毁 | 资源加载失败可重试 | 2 | - | Done | NovaLead-UI | [RmlUi界面与字形双端实测](../../tests/ui/evidence.md) |
| UI-02 | 管理文档样式依赖 | UI-01 | 加载后首次布局完成才启用输入 | 坏样式保留旧文档 | 2 | - | Done | NovaLead-UI | [RmlUi界面与字形双端实测](../../tests/ui/evidence.md) |
| UI-03 | 重排与脏标记 | UI-02 | 变更合并到一次布局 | 关闭后晚到通知无效 | 2 | - | Done | NovaLead-UI | [RmlUi界面与字形双端实测](../../tests/ui/evidence.md) |
| GEOM-01 | 提交几何与纹理 | UI-03 | 网格与图像参考一致 | 过期纹理拒绝 | 3 | - | Done | NovaLead-UI | [RmlUi界面与字形双端实测](../../tests/ui/evidence.md) |
| GEOM-02 | 映射裁剪和变换 | GEOM-01 | 高DPI嵌套窗口像素正确 | 裁剪退出不影响世界 | 2 | - | Done | NovaLead-UI | [RmlUi界面与字形双端实测](../../tests/ui/evidence.md) |
| GEOM-03 | 管理缓存几何 | GEOM-02 | 销毁后等提交完成再回收 | 换设备后重新生成 | 2 | - | Done | NovaLead-UI | [RmlUi界面与字形双端实测](../../tests/ui/evidence.md) |
| FONT-01 | 核对字体度量 | UI-03 | 字形宽度与最终字体一致 | 缺字回退可见 | 2 | - | Done | NovaLead-UI | [RmlUi界面与字形双端实测](../../tests/ui/evidence.md) |
| FONT-02 | 接入桌面字形栅格化 | FONT-01 | 混排中英文基线对齐 | 字体缺失回退到占位 | 3 | - | Done | NovaLead-UI | [RmlUi界面与字形双端实测](../../tests/ui/evidence.md) |
| FONT-03 | 接入浏览器和小游戏字形 | FONT-02 | Canvas像素与度量共用缩放 | 宿主返回空位图可重试 | 3 | - | Done | NovaLead-UI | [RmlUi界面与字形双端实测](../../tests/ui/evidence.md) |
| FONT-04 | 分配动态图集 | FONT-03 | 脏矩形仅上传变化区 | 图集满禁止覆盖在途页 | 2 | - | Done | NovaLead-UI | [RmlUi界面与字形双端实测](../../tests/ui/evidence.md) |
| FONT-05 | 淘汰旧页 | FONT-04 | 页代次变化触发几何失效 | 旧UV不能显示其他字符 | 2 | - | Done | NovaLead-UI | [RmlUi界面与字形双端实测](../../tests/ui/evidence.md) |
| FONT-06 | 适配输入法与主题 | FONT-05 | 候选文本与提交值分开 | 换主题失败不清除输入 | 2 | - | Done | NovaLead-UI | [RmlUi界面与字形双端实测](../../tests/ui/evidence.md) |
| MODEL-01 | 反射字段绑定 | UI-03 | 分数变化刷新关联文本 | 不存在字段拒绝挂接 | 2 | - | Done | NovaLead-UI | [RmlUi界面与字形双端实测](../../tests/ui/evidence.md) |
| MODEL-02 | 映射上行事件 | MODEL-01 | 复制类型参数到目标First | 重复通知只投递一次 | 2 | - | Done | NovaLead-UI | [RmlUi界面与字形双端实测](../../tests/ui/evidence.md) |
| MODEL-03 | 暴露脚本控件句柄 | MODEL-02 | 脚本查找和修改目标 | 文档关闭后句柄失效 | 2 | - | Done | NovaLead-UI | [RmlUi界面与字形双端实测](../../tests/ui/evidence.md) |
| MODEL-04 | 枚举可观察DOM | MODEL-03 | 输出布局版本及命中区域 | 隐藏节点不接受点击 | 2 | - | Done | NovaLead-UI | [RmlUi界面与字形双端实测](../../tests/ui/evidence.md) |
| HUD-01 | 验证暂停菜单 | MODEL-04,FONT-06,GEOM-03 | 暂停60后120个零步帧仍可操作 | 恢复从61开始 | 2 | - | Done | NovaLead-UI | [RmlUi界面与字形双端实测](../../tests/ui/evidence.md) |
| HUD-02 | 复核按键捕获 | HUD-01 | 松开再按才产生边沿 | 遮罩关闭不穿透 | 2 | - | Done | NovaLead-UI | [RmlUi界面与字形双端实测](../../tests/ui/evidence.md) |
| HUD-03 | 浏览器适配层图集与旋转 | HUD-02 | 中文按钮命中和像素一致 | 旧布局释放不能误触 | 3 | - | Done | Codex | 动态屏幕与弹窗[专项已退役](../../docs/adr/0022-showcase-regression.md)，缺当前证据。原小游戏项按[ADR-0020](../retired-0020.md)退场 |
| ASSET-01 | 分配类型化资产句柄 | - | 同资产相同版本可复用 | 跨类型访问拒绝 | 2 | - | Done | Codex | [资产水合与本地内容包双端实测](../../engine/asset/evidence.md) |
| ASSET-02 | 合并并发读取 | ASSET-01 | 同一版本仅读取一次 | 取消单个读者不影响其他人 | 2 | - | Done | Codex | [资产水合与本地内容包双端实测](../../engine/asset/evidence.md) |
| ASSET-03 | 验证候选载荷 | ASSET-02 | 大小和摘要匹配才进入待提交 | 损坏文件不替换现有载荷 | 2 | - | Done | Codex | [资产水合与本地内容包双端实测](../../engine/asset/evidence.md) |
| ASSET-04 | 管理发布与读租约 | ASSET-03 | 新读者看到新版本 | 旧读者退出前不回收 | 2 | - | Done | Codex | [资产水合与本地内容包双端实测](../../engine/asset/evidence.md) |
| ASSET-05 | 处理低内存回收 | ASSET-04 | 闲置项优先释放 | 在途引用不会被提前释放 | 2 | - | Done | Codex | [资产水合与本地内容包双端实测](../../engine/asset/evidence.md) |
| HYD-01 | 创建占位纹理请求 | ASSET-05 | 实体与判分区域立即可用 | 加载失败保留占位 | 2 | - | Done | Codex | [资产水合与本地内容包双端实测](../../engine/asset/evidence.md) |
| HYD-02 | 对接上传桥 | HYD-01 | 完成后只切换表现句柄 | 容量不足延后且有计数 | 2 | - | Done | Codex | [资产水合与本地内容包双端实测](../../engine/asset/evidence.md) |
| HYD-03 | 校验版本与会话 | HYD-02 | 取消后释放候选 | 晚到A不能覆盖B | 2 | - | Done | Codex | [资产水合与本地内容包双端实测](../../engine/asset/evidence.md) |
| HYD-04 | 处理设备重建 | HYD-03 | 按资产版本重新请求上传 | 失效令牌不得发布 | 2 | - | Done | Codex | [资产水合与本地内容包双端实测](../../engine/asset/evidence.md) |
| BUNDLE-01 | 解析本地清单 | ASSET-05 | 解析完整依赖闭包 | 路径越界及循环引用拒绝 | 2 | - | Done | Codex | [资产水合与本地内容包双端实测](../../engine/asset/evidence.md) |
| BUNDLE-02 | 分离内容命名空间 | BUNDLE-01 | 切包后存档和状态独立 | 旧资源回调不能跨包 | 2 | - | Done | Codex | [资产水合与本地内容包双端实测](../../engine/asset/evidence.md) |
| BUNDLE-03 | 切换候选世界 | BUNDLE-02 | 统一提交根与绑定 | 末项失败旧局仍可操作 | 3 | - | Done | Codex | [资产水合与本地内容包双端实测](../../engine/asset/evidence.md) |
| CROSS-01 | 分别封存三端壳 | WIN-03,WEB-03,HUD-02,BUNDLE-03 | 记录可执行依赖摘要 | 遗漏动态依赖拒绝 | 1 | - | Done | DSH | [桌面与Chrome同实例换包实测](../../tests/bundle/evidence.md) |
| CROSS-02 | 独立制作完整新题 | CROSS-01 | 新规则含不同胜负条件 | 预置菜单不能算通过 | 2 | - | Done | DSH | [桌面与Chrome同实例换包实测](../../tests/bundle/evidence.md) |
| CROSS-03 | 桌面同实例换包 | CROSS-02 | A到B再到A保持壳摘要 | 破坏B绑定后可继续操作A | 2 | - | Done | DSH | [桌面与Chrome同实例换包实测](../../tests/bundle/evidence.md) |
| CROSS-04 | 浏览器同实例换包 | CROSS-03 | 状态隔离且不重载页面 | 晚到上传不覆盖新局 | 2 | - | Done | DSH | [桌面与Chrome同实例换包实测](../../tests/bundle/evidence.md) |
| CROSS-05 | 小游戏换包 | CROSS-04,MINI-03 | 切回原局仍可响应 | 不同构建不得拼接结论 | 3 | 微信主机 | Planned | - | [原小游戏换包项（已按 ADR-0020 退场归档）](../retired-0020.md) |
| DEVICE-01 | 冻结设备矩阵 | - | 主测压力异构样本分别编号 | 缺机型列缺口 | 2 | - | Planned | - | [桌面浏览器历史采样，待真机](../../tests/device/evidence.md) |
| DEVICE-02 | 采集完整玩法峰值 | DEVICE-01 | 启动和切包归因同一制品 | 不可读指标单列 | 3 | 微信主机 | Planned | - | [桌面浏览器历史采样，待真机](../../tests/device/evidence.md) |
| DEVICE-03 | 采集四档吞吐 | DEVICE-02 | 实际呈现和积压均有记录 | 跳帧不冒充达标 | 3 | 微信主机 | Planned | - | [桌面浏览器历史采样，待真机](../../tests/device/evidence.md) |
| DEVICE-04 | 长稳与重开复测 | DEVICE-03 | 记录温升和恢复首帧 | 中断轮次保留原日志 | 3 | 微信主机 | Planned | - | [桌面浏览器历史采样，待真机](../../tests/device/evidence.md) |
| DEVICE-05 | 微信客户端复验触控、回放和中文 HUD | DEVICE-01,MINI-03,PLAY-06,HUD-03 | 同一制品冷启、旋转、切后台再回前台，校对首次输入、中文字形、命中及逐步轨迹 | 旧按压取消且只消费一次新输入，浏览器适配或注入 wx 不计真机 | 3 | 微信主机 | Planned | - | [已按 ADR-0020 退场归档；Native 真机见 Android 实测](../retired-0020.md) |
