#include "provider.hpp"

namespace nova::badge::impl {

Result Copy(const Definition& source, Definition& out) noexcept {
    const Result result = Validate(source);
    if (result.status == Status::Ok) {
        out = source;
    }
    return result;
}

} // namespace nova::badge::impl
