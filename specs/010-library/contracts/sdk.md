# 用独立安装包跑通第一帧

[最低公共契约](README.md) · [复核条件](first-consumer.md) · [开发与接手](../plan.md)

下面的工程使用 C++20、CMake 3.23 以上和 Windows x64 的 Visual Studio 2022 工具链。在 NovaEngine 根目录的同一 PowerShell 会话中执行命令。示例在系统临时目录下创建独立的 `$out`，请确认它位于仓外。每条命令成功后再执行下一条。实际验证环境和制品见 [01](../evidence/TASK-010-01.md)、[02](../evidence/TASK-010-02.md)。

## 安装 Runtime

```powershell
$out = Join-Path ([IO.Path]::GetTempPath()) ("NovaSDK-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path "$out/game"
cmake -S cmake/library -B "$out/core" -G "Visual Studio 17 2022" -A x64
cmake --build "$out/core" --config Release --parallel 2
cmake --install "$out/core" --config Release --prefix "$out/runtime"
```

同版安装头、静态库与 CMake 包一起移动。版本号用于筛选 API，不能证明工作区中不同日期的头和库可混用。独立验证时移开其他前缀、引擎源码和开发缓存，再配置外部项目。

## 游戏自己的入口

在 `$out/game` 新建两个文件。此例只有应用回调，不安装服务，启动和收尾都同步完成。第一次成功开帧时没有前一帧，时间增量为 0。应用收到一次帧回调，可以选择不推进任何模拟。

**CMakeLists.txt**

```cmake
cmake_minimum_required(VERSION 3.23)
project(MyGame LANGUAGES CXX)
find_package(NovaRuntime 1.0.0 EXACT CONFIG REQUIRED)
add_executable(my_game main.cpp)
target_link_libraries(my_game PRIVATE Nova::Runtime)
enable_testing()
add_test(NAME first_frame COMMAND my_game)
```

**main.cpp**

```cpp
#include <nova/frame.hpp>
#include <stdio.h>

namespace {
struct App {
    uint32_t calls = 0;
};

nova::Status Tick(void* context, const nova::FrameView& frame) noexcept {
    auto& app = *static_cast<App*>(context);
    ++app.calls;
    printf("frame=%llu elapsed=%llu calls=%u\n",
           static_cast<unsigned long long>(frame.token.frameId),
           static_cast<unsigned long long>(frame.elapsedNs),
           static_cast<unsigned>(app.calls));
    return nova::Status::Ok;
}
} // namespace

int main() {
    using namespace nova;
    RuntimeConfig config{};
    RuntimeToken runtime{};
    if (CreateRuntime(kRuntimeVersion, sizeof(config), &config, runtime) != Status::Ok) {
        return 1;
    }
    App app{};
    FrameReport report{};
    const bool ok = Start(runtime) == Status::Ok &&
        RunHeadlessFrame(runtime, {100, true}, {&app, Tick}, report) == Status::Ok &&
        report.token.runtime == runtime && report.token.frameId == 1 &&
        report.entered && report.closed && !report.submitted && app.calls == 1;
    if (RequestStop(runtime) != Status::Ok || Pump(runtime) != Status::Ok ||
        Release(runtime) != Status::Ok) {
        return 2;
    }
    return ok ? 0 : 3;
}
```

用安装包配置和运行。成功时能看见 `frame=1 elapsed=0 calls=1` 和 1 个通过的测试。

```powershell
cmake -S "$out/game" -B "$out/app" -G "Visual Studio 17 2022" -A x64 "-DCMAKE_PREFIX_PATH=$out/runtime"
cmake --build "$out/app" --config Release --parallel 2
ctest --test-dir "$out/app" -C Release --no-tests=error -V
```

应用有异步服务时，Host 在事件循环的每一轮检查状态并调用 `Pump`，就绪后再开帧。停止时先请求停止，保持应用与服务上下文有效，等 `QueryRuntime` 报告 `Stopped` 后才能释放。等待超出 Host 预算时可向 `ServiceSet::InspectOwners` 查询持有者。释放前可读 `QueryFailures` 取得业务首错和后续清理错误。参见[组合用例](../../../tests/library/frame/lifecycle/main.cpp)。

自有图形 Host 使用 `BeginFrame`、`DispatchFrame`、`EndFrame`。每次成功开帧必须恰好收尾一次，派发失败也要收尾。开帧被拒绝时不收尾。接收输入前明确获焦，失焦后旧代边沿作废。非所有者线程只用 `PostCompletion` 投递值。见[两种 Host](../../../tests/library/frame/main.cpp)与[输入、工作线程用例](../../../tests/library/frame/input.cpp)。

## 给项目生成类型

只有构建工具才需要下面的安装步骤和 Python 3.11 以上。此处安装纯注册包，不需要 Runtime。带服务的项目另用 `NOVA_BUILD_SERVICES=ON`，配置时提供对应目标的 Runtime 安装前缀，编译后再安装。接口和失败检查见 [03](../evidence/TASK-010-03.md) 和 [04](../evidence/TASK-010-04.md)。

```powershell
cmake -S engine/extension/package -B "$out/modules" -G "Visual Studio 17 2022" -A x64 -DNOVA_BUILD_SERVICES=OFF
cmake --install "$out/modules" --config Release --prefix "$out/tools"
cmake -S engine/reflection/package -B "$out/metadata" -G "Visual Studio 17 2022" -A x64
cmake --install "$out/metadata" --config Release --prefix "$out/tools"
$source = 'tests/library/metadata'
python -I -B "$out/tools/share/NovaMetadata/library_metadata.py" --registration "$out/tools/share/NovaModules/generate.py" --platform windows --project "$source/halo.json" --history "$source/history.json" --references "$source/references.json" --out "$out/types"
```

通过 CMake 取工具时，使用 `find_package(NovaMetadata 1.0.0 EXACT CONFIG REQUIRED COMPONENTS Generator)` 和 `NovaMetadata_GENERATOR`、`NovaMetadata_REGISTRATION`。项目的声明、身份历史、引用位置与生成文件分开保存。输出目录专供生成器使用，避免与手写源码混放。编译方式见[独立工具消费者](../../../tests/library/metadata/authoring/CMakeLists.txt)。

一个项目的全部选中类型共同生成一张游戏注册表和一张工具注册表，每个最终目标只编译自己的那一张。项目自己实现字段访问，生成物负责匹配约定和调用提供者。不要将多个各自包含 `SelectedTypes()` 的项目静态库拼起来，链接成功时仍可能只看到第一张表。开发检查另加 `--development` 并使用单独的开发输出及安装前缀。发行运行包中不分发生成器、调试入口和开发描述。
