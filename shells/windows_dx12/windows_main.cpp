#include "windows_host.hpp"

#include <native_package.hpp>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    using namespace nova;
    return windows::RunWindowsGame({native::Target(), native::Backend(), native::Prepare, native::Ready,
                                    native::Shutdown, native::PackageError});
}
