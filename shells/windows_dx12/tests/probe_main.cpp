#include "../windows_host.hpp"

#include <native_package.hpp>

#include <stdio.h>

int main() {
    using namespace nova;
    const StringView build = native::BuildId();
    printf("NOVA_BUILD %.*s\n", static_cast<int>(build.Size()), build.Data());
    fflush(stdout);
    const int code = windows::RunWindowsGame({native::Target(), native::Backend(), native::Prepare,
                                               native::Ready, native::Shutdown, native::PackageError});
    printf("NOVA_EXIT %d\n", code);
    return code;
}
