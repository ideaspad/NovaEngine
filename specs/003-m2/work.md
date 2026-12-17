# M2 实施任务

[功能与技术章节](../coverage.md) · [工作包索引](../../docs/TASKS.md) · [执行规则](../../docs/engineering/WORK.md)

**DEV** 设备抽象（[TASK-003-01](../003-m2/tasks.md)） · **GPU** GPU资源（[TASK-003-01](../003-m2/tasks.md)） · **SL** 离线编译（[TASK-003-01](../003-m2/tasks.md)） · **BIND** 资源绑定（[TASK-003-01](../003-m2/tasks.md)） · **CMD** 命令流（[TASK-003-01](../003-m2/tasks.md)） · **SYNC** 同步跟踪（[TASK-003-01](../003-m2/tasks.md)） · **PASS** 渲染调度（[TASK-003-01](../003-m2/tasks.md)） · **NULL** 空图形后端（[TASK-003-01](../003-m2/tasks.md)） · **VK** Vulkan后端（[TASK-003-01](../003-m2/tasks.md)） · **GL** WebGL2后端（[TASK-003-01](../003-m2/tasks.md)） · **CONF** 后端一致性（[TASK-003-02](../003-m2/tasks.md)） · **CAM** 二维相机（[TASK-003-03](../003-m2/tasks.md)） · **DRAW** 二维提取（[TASK-003-03](../003-m2/tasks.md)） · **CAN** 画布合成（[TASK-003-03](../003-m2/tasks.md)） · **BATCH** 画序与合批（[TASK-003-03](../003-m2/tasks.md)）

前置列补充所属工作包的依赖。量级为初估，工期与证据分开核对。每项同时执行所属 TEST 的适用断言。

| 子项 | 交付 | 前置 | 验收操作与预期 | 反例与恢复 | 量级 | 独占条件 | 状态 | 负责人 | 证据 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| DEV-01 | 分离公开头与后端 | TASK-002-01 | 纯接口可独立编译 | 引入私有SDK触发失败 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| DEV-02 | 枚举适配器 | DEV-01 | 按能力选择设备 | 缺必要特性时列出差集 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| DEV-03 | 建立格式能力表 | DEV-02 | 逐格式返回读写采样能力 | 未知格式不能宣称支持 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| DEV-04 | 创建设备与队列 | DEV-03 | 默认设备可提交空帧 | 中途失败回收已建对象 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| DEV-05 | 分配代际资源句柄 | DEV-04 | 设备重建后新句柄有效 | 跨设备与旧代访问拒绝 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| DEV-06 | 绑定释放所有者 | DEV-05 | 最后CPU引用交回设备 | 误线程释放转交所有者 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| GPU-01 | 规范化缓冲描述 | DEV-06 | 顶点与索引用途可分辨 | 容量溢出拒绝 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| GPU-02 | 校验上传区间 | GPU-01 | 末字节恰好落在容量内 | 偏移越界不提交 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| GPU-03 | 规范化纹理描述 | GPU-02 | 逐级尺寸与格式可复算 | 不支持组合拒绝 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| GPU-04 | 管理纹理视图 | GPU-03 | 合法层与级别可独立采样 | 错误范围不生成视图 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| GPU-05 | 管理采样器 | GPU-04 | 等价描述命中同一缓存 | 不支持过滤模式拒绝 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| GPU-06 | 实现上传环分配 | GPU-05 | 跨帧回绕保持对齐 | 在途段未退不能覆盖 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| GPU-07 | 建立提交令牌 | GPU-06 | 每次成功提交推进完成点 | 失败不伪造令牌 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| GPU-08 | 延迟销毁队列 | GPU-07 | 最后相关提交完成才回收 | 延迟三帧无重复释放 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| SL-01 | 规范着色器输入 | TASK-001-04 | 入口阶段与宏进入缓存键 | 错误入口报告源位置 | 2 | - | Done | Codex | [离线着色器编译实测](../../tools/shader_compiler/evidence.md) |
| SL-02 | 编译中间表示 | SL-01 | 固定源重复构建一致 | 坏源码不污染缓存 | 3 | - | Done | Codex | [离线着色器编译实测](../../tools/shader_compiler/evidence.md) |
| SL-03 | 输出反射清单 | SL-02 | 字段偏移与绑定可回查 | 冲突槽位拒绝 | 2 | - | Done | Codex | [离线着色器编译实测](../../tools/shader_compiler/evidence.md) |
| SL-04 | 导出GLSL目标 | SL-03 | 真实编译核对精度和绑定 | 不兼容特性不静默替换 | 3 | - | Done | Codex | [离线着色器编译实测](../../tools/shader_compiler/evidence.md) |
| SL-05 | 固定变体索引 | SL-04 | 依赖变更使关联项失效 | 旧反射摘要不可复用 | 2 | - | Done | Codex | [离线着色器编译实测](../../tools/shader_compiler/evidence.md) |
| BIND-01 | 校验绑定布局 | GPU-08,SL-05 | 四组资源按更新频率分区 | 重复槽拒绝 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| BIND-02 | 创建不可变绑定组 | BIND-01 | 引用在命令期间有效 | 纹理类型不符拒绝 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| BIND-03 | 编译顶点输入 | BIND-02 | 步长与反射签名一致 | 越界属性拒绝 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| BIND-04 | 定义混合与深度状态 | BIND-03 | 分离颜色和深度写入 | 缺附件时拒绝错误写入 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| BIND-05 | 缓存管线对象 | BIND-04 | 同描述复用编译结果 | 设备重建后旧缓存失效 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| CMD-01 | 管理线性命令区 | GPU-08 | 写入后按顺序解码 | 不足容纳整条时不推进 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| CMD-02 | 编码渲染通道边界 | CMD-01 | 合法嵌套状态可查询 | 重复开始同一通道失败 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| CMD-03 | 编码清屏与拷贝 | CMD-02 | 读写区域可追踪 | 未初始化来源禁止读取 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| CMD-04 | 编码绘制与索引范围 | CMD-03 | 批次参数可回放 | 非法顶点偏移定位到命令 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| CMD-05 | 冻结提交序列 | CMD-04 | 提交后命令不可变 | 未结束通道不提交 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| SYNC-01 | 追踪资源使用区间 | CMD-05 | 独立层面单独记账 | 重叠非法使用被拒 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| SYNC-02 | 推导状态转换 | SYNC-01 | 相邻读操作避免冗余转换 | 写后读必须有屏障 | 3 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| SYNC-03 | 生成访问与阶段掩码 | SYNC-02 | 上传后采样明确可见 | 未声明用途返回诊断 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| SYNC-04 | 合并兼容屏障 | SYNC-03 | 批量与逐条执行一致 | 跨写冲突不可合并 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| SYNC-05 | 提交候选状态 | SYNC-04 | 成功后才替换状态表 | 提交失败保留旧状态 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| PASS-01 | 注册有序槽位 | SYNC-05,BIND-05 | 相同优先级按稳定顺序 | 重复注册拒绝 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| PASS-02 | 声明附件读写 | PASS-01 | 清除后可加载 | 禁用首清除后报告非法读 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| PASS-03 | 创建离屏目标 | PASS-02 | 纹理可在下一通道读取 | 同一附件反馈环拒绝 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| PASS-04 | 管理视口缩放 | PASS-03 | 独立离屏尺寸不干扰主画面 | 零面积跳过并可恢复 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| PASS-05 | 重建窗口资源 | PASS-04 | 调整分辨率后重算附件 | 旧提交结束前保留旧资源 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| NULL-01 | 解释命令状态 | PASS-05 | 输出可比较的资源轨迹 | 缺少管线时拒绝绘制 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| NULL-02 | 注入提交失败 | NULL-01 | 重试后状态与首轮成功一致 | 失败后未定义数据不可读 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| NULL-03 | 核对销毁顺序 | NULL-02 | 资源计数清零 | 重复回收报首个错误 | 2 | - | Done | DSH | [RHI核心与空后端双端实测](../../engine/rendering/rhi/evidence.md) |
| VK-01 | 建立实例与队列 | NULL-03 | 用最小表面夹具枚举扩展并选择图形队列 | 缺验证层单列环境缺口 | 3 | - | Done | Codex | [Vulkan 1.3 RTX 2070实测](../../engine/rendering/rhi/backends/vulkan/evidence.md) |
| VK-02 | 接入表面能力 | VK-01 | 选择合法显示格式和尺寸 | 不可呈现队列拒绝 | 2 | - | Done | Codex | [Vulkan 1.3 RTX 2070实测](../../engine/rendering/rhi/backends/vulkan/evidence.md) |
| VK-03 | 创建交换链 | VK-02 | 按实际图像数建视图 | 最小化后可恢复 | 3 | - | Done | Codex | [Vulkan 1.3 RTX 2070实测](../../engine/rendering/rhi/backends/vulkan/evidence.md) |
| VK-04 | 接入私有内存分配 | VK-03 | 按用途创建缓冲和图像 | 部分分配失败逆序回收 | 3 | - | Done | Codex | [Vulkan 1.3 RTX 2070实测](../../engine/rendering/rhi/backends/vulkan/evidence.md) |
| VK-05 | 映射上传与可见范围 | VK-04 | 非一致内存刷新对齐 | 错误范围阻止提交 | 2 | - | Done | Codex | [Vulkan 1.3 RTX 2070实测](../../engine/rendering/rhi/backends/vulkan/evidence.md) |
| VK-06 | 映射描述符 | VK-05 | 布局与反射一致 | 池耗尽返回明确失败 | 2 | - | Done | Codex | [Vulkan 1.3 RTX 2070实测](../../engine/rendering/rhi/backends/vulkan/evidence.md) |
| VK-07 | 编译图形管线 | VK-06 | 实际格式参与缓存 | 附件数量变化不能复用 | 3 | - | Done | Codex | [Vulkan 1.3 RTX 2070实测](../../engine/rendering/rhi/backends/vulkan/evidence.md) |
| VK-08 | 翻译绘制命令 | VK-07 | 空帧与双通道可回读 | 错误状态定位到命令索引 | 3 | - | Done | Codex | [Vulkan 1.3 RTX 2070实测](../../engine/rendering/rhi/backends/vulkan/evidence.md) |
| VK-09 | 翻译同步屏障 | VK-08 | 上传后读取无告警 | 注入漏屏障由对照检出 | 3 | - | Done | Codex | [Vulkan 1.3 RTX 2070实测](../../engine/rendering/rhi/backends/vulkan/evidence.md) |
| VK-10 | 隔离呈现信号量 | VK-09 | 按交换图像安全复用 | 取图失败不等待未提交帧 | 3 | - | Done | Codex | [Vulkan 1.3 RTX 2070实测](../../engine/rendering/rhi/backends/vulkan/evidence.md) |
| VK-11 | 恢复失效交换链 | VK-10 | 变尺寸后下一帧可显示 | 旧代图像不得再提交 | 3 | - | Done | Codex | [Vulkan 1.3 RTX 2070实测](../../engine/rendering/rhi/backends/vulkan/evidence.md) |
| VK-12 | 清理设备与在途对象 | VK-11 | 重复启动退出无泄漏 | 失效设备不假定完成点可等 | 2 | - | Done | Codex | [Vulkan 1.3 RTX 2070实测](../../engine/rendering/rhi/backends/vulkan/evidence.md) |
| GL-01 | 初始化上下文 | VK-12 | 用独立画布夹具实测限制写入能力表 | 创建失败返回不可用 | 2 | - | Done | DSH | [WebGL2 Chrome实测](../../engine/rendering/rhi/backends/webgl2/evidence.md) |
| GL-02 | 映射缓冲区 | GL-01 | 上传子区间后结果可读 | 堆增长后废弃旧视图 | 2 | - | Done | DSH | [WebGL2 Chrome实测](../../engine/rendering/rhi/backends/webgl2/evidence.md) |
| GL-03 | 管理纹理与像素对齐 | GL-02 | 奇数行宽图像正确上传 | 下一次上传不继承错误对齐 | 2 | - | Done | DSH | [WebGL2 Chrome实测](../../engine/rendering/rhi/backends/webgl2/evidence.md) |
| GL-04 | 构造帧缓冲 | GL-03 | 颜色深度匹配可读回 | 不完整附件拒绝绘制 | 2 | - | Done | DSH | [WebGL2 Chrome实测](../../engine/rendering/rhi/backends/webgl2/evidence.md) |
| GL-05 | 分配纹理单元 | GL-04 | 采样器按反射稳定映射 | 超出上限明确失败 | 2 | - | Done | DSH | [WebGL2 Chrome实测](../../engine/rendering/rhi/backends/webgl2/evidence.md) |
| GL-06 | 校验统一缓冲布局 | GL-05 | 字段偏移可与宿主比较 | 错误对齐拒绝绑定 | 2 | - | Done | DSH | [WebGL2 Chrome实测](../../engine/rendering/rhi/backends/webgl2/evidence.md) |
| GL-07 | 编译并链接程序 | GL-06 | 两阶段日志可定位源码 | 链接失败保留旧程序 | 3 | - | Done | DSH | [WebGL2 Chrome实测](../../engine/rendering/rhi/backends/webgl2/evidence.md) |
| GL-08 | 绑定顶点数组 | GL-07 | 实例属性步进正确 | 切回非实例绘制清除残留 | 2 | - | Done | DSH | [WebGL2 Chrome实测](../../engine/rendering/rhi/backends/webgl2/evidence.md) |
| GL-09 | 翻译坐标与深度 | GL-08 | 视口和裁剪只翻转一次 | 离屏二次采样不倒置 | 2 | - | Done | DSH | [WebGL2 Chrome实测](../../engine/rendering/rhi/backends/webgl2/evidence.md) |
| GL-10 | 缓存绘制状态 | GL-09 | 透明混合与参考一致 | 外部修改后显式失效 | 2 | - | Done | DSH | [WebGL2 Chrome实测](../../engine/rendering/rhi/backends/webgl2/evidence.md) |
| GL-11 | 处理上下文丢失 | GL-10 | 重建资源后恢复绘制 | 旧代句柄全部失效 | 3 | - | Done | DSH | [WebGL2 Chrome实测](../../engine/rendering/rhi/backends/webgl2/evidence.md) |
| CONF-01 | 固定图像基准 | - | 保存分辨率与逐通道容差 | 事后放宽容差须另开批次 | 2 | - | Done | DSH | [三后端一致性与Golden像素实测](../../tests/rhi/evidence.md) |
| CONF-02 | 对照三后端命令 | CONF-01 | 相同输入轨迹一致 | 非法命令报告相同序号 | 2 | - | Done | DSH | [三后端一致性与Golden像素实测](../../tests/rhi/evidence.md) |
| CONF-03 | 真实后端逐像素对比 | CONF-02 | 纹理边角和深度读回匹配 | 超差输出差异图 | 3 | 图形主机 | Done | DSH | [三后端一致性与Golden像素实测](../../tests/rhi/evidence.md) |
| CONF-04 | 动态销毁压测 | CONF-03 | 在途对象最终清空 | 验证层警告也计失败 | 2 | 图形主机 | Done | DSH | [三后端一致性与Golden像素实测](../../tests/rhi/evidence.md) |
| CONF-05 | 交叉复测窗口恢复 | CONF-04 | 重建前后首帧可比较 | 失去设备后旧资源无法复用 | 2 | 图形主机 | Done | DSH | [三后端一致性与Golden像素实测](../../tests/rhi/evidence.md) |
| CAM-01 | 计算逻辑坐标到像素视口的映射 | - | 四种缩放与背景覆盖可复核 | 零宽高无除零 | 2 | - | Done | Camera2D | [二维相机双端实测](../../engine/camera/2d/evidence.md) |
| CAM-02 | 处理安全区域 | CAM-01 | 旋转与键盘变化更新有效矩形 | 负面积布局显式拒绝 | 2 | - | Done | Camera2D | [二维相机双端实测](../../engine/camera/2d/evidence.md) |
| CAM-03 | 构造正逆坐标转换 | CAM-02 | 四角及中心拾取往返 | 奇异矩阵不产生伪命中 | 2 | - | Done | Camera2D | [二维相机双端实测](../../engine/camera/2d/evidence.md) |
| CAM-04 | 更新相机快照 | CAM-03 | 多个视口分别消费 | 版本不匹配丢弃旧点击 | 2 | - | Done | Camera2D | [二维相机双端实测](../../engine/camera/2d/evidence.md) |
| CAM-05 | 相机跟随与减震 | CAM-04 | 固定轨迹下输出可对照 | 暂停后不累计跳变 | 2 | - | Done | Camera2D | [二维相机双端实测](../../engine/camera/2d/evidence.md) |
| DRAW-01 | 冻结可见对象 | TASK-002-02 | 同一场景提取稳定标识 | 提取后销毁不解引用旧对象 | 2 | - | Done | Renderer2D | [二维渲染与合批双端实测](../../engine/rendering/renderer_2d/evidence.md) |
| DRAW-02 | 编码精灵四边形 | DRAW-01 | 48字节实例布局两端一致 | 错位属性检查失败 | 2 | - | Done | Renderer2D | [二维渲染与合批双端实测](../../engine/rendering/renderer_2d/evidence.md) |
| DRAW-03 | 编码索引网格 | DRAW-02 | 20字节顶点与索引配对 | 越界索引拒绝 | 2 | - | Done | Renderer2D | [二维渲染与合批双端实测](../../engine/rendering/renderer_2d/evidence.md) |
| DRAW-04 | 计算图集纹理坐标 | DRAW-03 | 裁边旋转图块方向正确 | 空图块不污染后续绘制 | 2 | - | Done | Renderer2D | [二维渲染与合批双端实测](../../engine/rendering/renderer_2d/evidence.md) |
| DRAW-05 | 保存绘制状态快照 | DRAW-04 | 变换和透明度逐项生效 | 栈下溢保持旧状态 | 2 | - | Done | Renderer2D | [二维渲染与合批双端实测](../../engine/rendering/renderer_2d/evidence.md) |
| DRAW-06 | 输出可见性裁剪 | DRAW-05 | 边缘相交精灵保留 | 不可见元素不生成批次 | 2 | - | Done | Renderer2D | [二维渲染与合批双端实测](../../engine/rendering/renderer_2d/evidence.md) |
| CAN-01 | 创建双画布 | DRAW-06,CAM-05 | 相机移动只改变世界画布 | 重复注册不叠画 | 2 | - | Done | Renderer2D | [二维渲染与合批双端实测](../../engine/rendering/renderer_2d/evidence.md) |
| CAN-02 | 投影角色血条 | CAN-01 | 屏幕锚点随目标更新 | 目标消失后标记隐藏 | 2 | - | Done | Renderer2D | [二维渲染与合批双端实测](../../engine/rendering/renderer_2d/evidence.md) |
| CAN-03 | 合成离屏纹理 | CAN-02 | 不同分辨率视口均清晰 | 重建中不读取已释放页 | 2 | - | Done | Renderer2D | [二维渲染与合批双端实测](../../engine/rendering/renderer_2d/evidence.md) |
| CAN-04 | 交叠裁剪 | CAN-03 | 父子矩形取交集 | 退出后恢复原裁剪 | 2 | - | Done | Renderer2D | [二维渲染与合批双端实测](../../engine/rendering/renderer_2d/evidence.md) |
| BATCH-01 | 生成稳定排序键 | CAN-04 | 打乱存储后画序一致 | 同层透明元素不穿插 | 2 | - | Done | Renderer2D | [二维渲染与合批双端实测](../../engine/rendering/renderer_2d/evidence.md) |
| BATCH-02 | 实例相邻合批 | BATCH-01 | 连续同状态精灵合并 | 材质改变必须断批 | 2 | - | Done | Renderer2D | [二维渲染与合批双端实测](../../engine/rendering/renderer_2d/evidence.md) |
| BATCH-03 | 网格合批 | BATCH-02 | 索引重定位与逐项绘制一致 | 索引容量到限安全拆分 | 2 | - | Done | Renderer2D | [二维渲染与合批双端实测](../../engine/rendering/renderer_2d/evidence.md) |
| BATCH-04 | 多纹理槽分配 | BATCH-03 | 图集复用减少绑定 | 槽满保序换批 | 2 | - | Done | Renderer2D | [二维渲染与合批双端实测](../../engine/rendering/renderer_2d/evidence.md) |
| BATCH-05 | 混排网格与实例 | BATCH-04 | 核对混排顺序与裁剪，原参考像素要求由 CHECK-01 复验 | 跨裁剪边界不合并 | 2 | - | Done | Renderer2D | [命令专项，像素待复验](../../engine/rendering/renderer_2d/evidence.md) |
| BATCH-06 | 上传分片 | BATCH-05 | 固定容量下按序分片绘制 | 在途段满不能覆盖 | 2 | - | Done | Renderer2D | [二维渲染与合批双端实测](../../engine/rendering/renderer_2d/evidence.md) |
| BATCH-07 | 输出断批诊断 | BATCH-06 | 每次断批关联原因 | 缺失指标不计为零 | 2 | - | Done | Renderer2D | [二维渲染与合批双端实测](../../engine/rendering/renderer_2d/evidence.md) |
| BATCH-08 | 添加二维调试绘制 | BATCH-07 | 线框叠加不改变业务画序 | 关闭后不残留顶点 | 2 | - | Done | Renderer2D | [二维渲染与合批双端实测](../../engine/rendering/renderer_2d/evidence.md) |
| BATCH-09 | 四档初测 | BATCH-08 | 记录各档上传量与CPU搬运量 | 超载保留尾帧样本 | 2 | - | Done | Renderer2D | [二维渲染与合批双端实测](../../engine/rendering/renderer_2d/evidence.md) |
