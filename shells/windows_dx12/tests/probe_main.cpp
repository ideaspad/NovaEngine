#include "../windows_host.hpp"

#include <native_package.hpp>

#include <stdio.h>
#include <string.h>

int main(int argc, char** argv) {
    using namespace nova;
#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
    if (argc != 2 || strcmp(argv[1], "--exercise-local-device-removal") != 0)
        return 2;
    constexpr bool validation = true;
#else
    (void)argv;
    if (argc != 1)
        return 2;
    constexpr bool validation = false;
#endif
    const StringView build = native::BuildId();
    printf("NOVA_BUILD %.*s\n", static_cast<int>(build.Size()), build.Data());
    fflush(stdout);
    const int code = windows::RunWindowsGame({native::Target(), native::Backend(), native::Prepare,
                                               native::Ready, native::Shutdown, native::PackageError}, validation);
    printf("NOVA_EXIT %d\n", code);
    return code;
}
