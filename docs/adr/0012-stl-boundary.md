# ADR-0012 自有 C++ 禁用 STL，第三方依赖内部允许使用

状态：Accepted

决定依据：[2026-12-14 项目用户明确调整禁用范围](../rfc/0003-foundation.md)

本决定取代 [ADR-0011](0011-no-stl.md)。以代码归属判断。引擎、工具、自有插件、探针、测试、项目生成代码、项目新增补丁、适配层和 [Godot 迁入的 Foundation](0013-godot-foundation.md) 均禁用 STL，包括别名和包装。按用户指出的 [Godot 指南](https://contributing.godotengine.org/en/latest/development/engine/cpp_usage_guidelines.html#disallowed-features)和[官方 FAQ](https://docs.godotengine.org/en/stable/about/faq.html#why-does-godot-not-use-stl-standard-template-library)区分标准容器与语言支持。禁用标准容器、字符串及替代引擎设施的 STL 组件。保留类型特征、初始化列表、移动、转发、原子及线程原语，具体见 [C++ 规范](../engineering/CPP_STYLE.md)。

第三方原版源码、其内部生成物及预编译库可使用 STL。私有接入文件允许包含引入标准库的供应商头。项目代码不得自行使用其中的标准容器、类型别名或算法。对外仅传值、借用区间、句柄及显式释放函数。第三方专属类型封装在内部，禁止异常跨越边界。

无标准库头的严格构建保留为共用空壳对照，常规目标允许使用上述原语。混合目标允许第三方带入运行库，区分引入者、检查公共头独立编译和整包成本。最终二进制出现标准库符号本身不足以判定违规。升级依赖、换生成器或改 ABI 时按[边界用例](../third-party.md)复测。
