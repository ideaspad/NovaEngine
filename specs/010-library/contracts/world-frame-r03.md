# R03 的 World 绘制帧校验

关联 [R03 集成](integration-r03.md) 和 [LBWORLD-03](../work.md)。直接提交绘制前，World 需要确认调用方的两个帧凭据都属于当前应用帧。原有 RuntimeInfo 只报告 InFrame 状态。FrameMount 依赖资源服务，独立 World 可接入自有资源提供者，不能引入该依赖。

在现有 frame.hpp 增加只读函数 `ValidateFrame(RuntimeToken, FrameToken)`。所有者线程可在帧回调内核对活动帧及其 Runtime 身份。未开帧、已收尾或凭据不匹配返回 Stale，不推进时间、消费输入或修改帧。SubmitDraws 在资源回调、保留读者和绘制前拒绝不匹配的帧。既有跨 Runtime 和帧外调用诊断保持不变。

原类型布局、协议、调用方式和依赖方向不变。新增静态链接符号要求 Runtime、World、SDK、平台套件和调用方同版重建。项目沿用 FrameWork.submit 传入的本次帧凭据，不能把前次凭据同时作为 current 和 request.frame 重用。回归覆盖同值错帧、正确帧重试及无额外读者。
