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

## Windows 目录重定位

SDK 安装、导出与消费允许中文及空格。CMake 包配置使用 `get_filename_component(... REALPATH)` 核对实际来源，安装阶段从安装前缀解析绝对路径。继续拒绝混用两个前缀的目标、同名包冲突、输出覆盖和不合规链接输入。

- Windows 上的 CMake 在部分路径操作中会直接异常退出。构建器为受影响的子进程创建可写的 ASCII 临时目录，优先使用系统临时目录，再尝试构建目录及其祖先。临时目录不得位于待复制的缓存或工具树内部。找不到可用位置时返回明确错误。无需给工程改名、切换系统语言或修改全局环境。
- Web 的独立 `link` 按调用者当前目录解析显式相对 `EM_CACHE`。中文缓存使用临时副本，依赖校验完成后回收。Android 交叉构建的 NDK 临时入口须贯穿配置、编译和安装，不能把指向临时入口的旧 CMake 缓存当作下一轮的有效输入。
- Windows SDK 必须保留实际对象文件的顺序和名称，允许同名成员。调试路径和成员路径不能暴露生产目录。SDK 文件集合发生变化后须重新组包，原生和 Web 两端均从新 ZIP 解包链接并运行。复跑命令见[消费说明](../../../tests/library/platform/README.md)。

### 直接调用 CMake

仓库根工程先启用 C 再启用 C++，第二次查找会遇到已缓存的链接器路径。Windows Ninja 使用 4.3 以前的 CMake 时，[根入口](../../../CMakeLists.txt)只在 `project()` 内采用 [CMP0125](https://cmake.org/cmake/help/v4.2/policy/CMP0125.html) 的兼容行为，避开受影响的路径转换。结束后恢复项目原策略。3.31.6 和 4.2.3 可能提示旧策略已弃用，4.3 及以上不切换策略。

Windows 上的旧版 Ninja 生成器会在 `project()` 发现 C++ 编译器时进入受影响的 CMake 路径搜索，可能以 `0xC0000409` 退出。此时还没有执行消费者的 `find_package()`。仓内独立的 C++ 库和 Windows 托管探针在 `project()` 前引入 [NovaWindowsCompiler.cmake](../../../cmake/library/NovaWindowsCompiler.cmake)，让工具链和顶层钩子先设置编译器。已有的编译器、`CXX` 及必需参数优先。仅在本机 Windows Ninja 缺少选择时按 PATH 搜索，交叉目标继续由各自工具链处理。

外部工程不必包含仓库脚本。Windows 可在当前进程优先使用 [Kitware CMake 4.5.2 x64](https://github.com/Kitware/CMake/releases/download/v4.5.2/cmake-4.5.2-windows-x86_64.zip)（ZIP SHA-256 `146cb18047db605762c0ac1297fc52236d6d03ac0b866a40bbd680534d96d01d`）。本轮原样运行通过的最早实测版本是 4.3.0。SDK 入口最低版本仍为 3.23，仓库根工程最低版本为 3.22。

使用受影响的旧版本时，让 CMake 子进程从单独的可写 ASCII 目录启动。以下 PowerShell 示例中的 `$safe` 是这个已存在的目录，`$source`、`$build`、`$sdk` 均为绝对路径，可含中文和空格。Web 工具缓存与 Android NDK 另有工具链内部路径转换，优先使用上面的构建器入口。

```powershell
cmake -E chdir "$safe" cmake -S "$source" -B "$build" -G Ninja "-DCMAKE_PREFIX_PATH=$sdk" -DCMAKE_BUILD_TYPE=Release
if ($LASTEXITCODE) { throw "CMake configure failed" }
cmake -E chdir "$safe" cmake --build "$build"
if ($LASTEXITCODE) { throw "CMake build failed" }
```

### MSVC 与 Ninja 的增量编译

仓库根和使用上述编译器入口的独立库在配置时读取真实的 `/showIncludes` 输出。中文控制台的输入、输出编码可能不同。对接受 UTF-8 的 Ninja，若编译器输出本地编码，[依赖模块](../../../cmake/NovaMsvcIncludes.cmake)会把包含路径和诊断一起转为 UTF-8。编码已经一致时直接使用编译器。配置和构建之间切换代码页会使已有依赖不可信，出现拒绝时回到原终端，或在目标终端重新配置并构建。无需修改系统代码页。外部消费者负责自身的编译器设置，已安装的包不会改变调用方的控制台或编译规则。

外部项目首次构建可照常使用独立 SDK。若已出现修改公开头后没有重编，或在中文路径下反复重编，先把这一个模块复制到消费者自己的目录。下例沿用上文的绝对路径和 ASCII 进程目录，项目名取自 [NovaEmbed](../../../tests/library/embed/CMakeLists.txt)。其他项目把变量中的 `NovaEmbed` 换为自己的 `project()` 名称。在原构建目录重新配置，核对已安装头确实进入依赖记录。项目已自定义同名钩子时，在原钩子中显式包含模块并保留既有逻辑。

```powershell
$helper = Join-Path $source 'NovaMsvcIncludes.cmake'
cmake -E chdir "$safe" cmake -S "$source" -B "$build" "-DCMAKE_PROJECT_NovaEmbed_INCLUDE:FILEPATH=$helper"
if ($LASTEXITCODE) { throw '消费者配置失败' }
cmake -E chdir "$safe" cmake --build "$build"
if ($LASTEXITCODE) { throw '消费者重建失败' }
ninja -C "$build" -t deps | Select-String 'runtime.hpp'
```
