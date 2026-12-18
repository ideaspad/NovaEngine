#include "native_package.hpp"

// Link-only test. No generated game, runtime initialization or device execution.
namespace nova::native {

StringView Target() noexcept {
    return "ios";
}

StringView Backend() noexcept {
    return "Metal";
}

StringView BuildId() noexcept {
    return "nova-0123456789abcdef";
}

bool Prepare(runtime2d::ProjectConfig&) noexcept {
    return false;
}

bool Ready(runtime2d::Runtime2DApp&) noexcept {
    return false;
}

void Shutdown() noexcept {}

} // namespace nova::native
