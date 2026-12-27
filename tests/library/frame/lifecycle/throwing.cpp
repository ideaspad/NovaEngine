#include <nova/runtime.hpp>

namespace {
struct ScopedBorrow {
    unsigned& releases;
    ~ScopedBorrow() noexcept { ++releases; }
};

void Update(bool fail, unsigned& writes, unsigned& releases) {
    ScopedBorrow borrow{releases};
    ++writes;
    if (fail) {
        throw 73;
    }
}
} // namespace

// No exception object, reference or error text crosses this boundary.
nova::Status RunPrivateUpdate(bool fail, unsigned& writes, unsigned& releases, unsigned& caught) noexcept {
    try {
        Update(fail, writes, releases);
        return nova::Status::Ok;
    } catch (...) {
        ++caught;
        return nova::Status::Failed;
    }
}
