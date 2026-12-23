#include "package_mount.hpp"
#include "device/arena_tick.hpp"
#include <stdio.h>

using namespace nova;

namespace {
struct App {
    bool published = false;
    bool registered = false;
    unsigned bindCalls = 0;
    unsigned readyCalls = 0;
    Error failure{};
    bool IsInitialized() const noexcept { return published; }
};

Error currentError{};
Error PackageError() noexcept { return currentError; }

bool Ready(App& app) noexcept {
    ++app.readyCalls;
    if (!app.published || app.bindCalls != 1 || app.failure.code != ErrorCode::Ok) {
        currentError = app.failure;
        return false;
    }
    app.registered = true;
    return true;
}
} // namespace

#define CHECK(expr) do { if (!(expr)) { printf("failed at %d: %s\n", __LINE__, #expr); return 1; } } while (0)

int main() {
    App owner{}, other{};
    bool failBind = true;
    auto bind = [&]() noexcept -> Result<void> {
        ++owner.bindCalls;
        if (failBind) return Error{ErrorCode::DeviceLost, "test", "bind refused", 17};
        return {};
    };
    using Mount = ios_host::InitialMount<App, decltype(bind)>;
    using Callback = Result<void> (*)(void*, App&) noexcept;
    Callback callback = Mount::Apply;
    Mount first{owner, bind, Ready, PackageError};
    CHECK(callback(nullptr, owner).IsErr());
    CHECK(callback(&first, owner).IsErr() && !first.attempted);
    other.published = true;
    CHECK(callback(&first, other).IsErr() && !first.attempted && owner.bindCalls == 0);
    owner.published = true;
    auto rejected = callback(&first, owner);
    CHECK(rejected.Code() == ErrorCode::DeviceLost && rejected.GetError().position == 17 &&
          owner.bindCalls == 1 && owner.readyCalls == 0);
    CHECK(callback(&first, owner).IsErr() && owner.bindCalls == 1);

    owner = {};
    owner.published = true;
    failBind = false;
    owner.failure = {ErrorCode::IncompatibleContent, "assets", "wrong catalog", 48};
    Mount second{owner, bind, Ready, PackageError};
    CHECK(second.Failure("missing").code == ErrorCode::InvalidState);
    rejected = callback(&second, owner);
    CHECK(rejected.Code() == ErrorCode::IncompatibleContent && rejected.GetError().position == 48 &&
          owner.bindCalls == 1 && owner.readyCalls == 1 && !owner.registered);
    CHECK(callback(&second, owner).IsErr() && owner.readyCalls == 1);

    owner = {};
    owner.published = true;
    Mount retry{owner, bind, Ready, PackageError};
    CHECK(callback(&retry, owner) && owner.registered && owner.bindCalls == 1 && owner.readyCalls == 1);
    CHECK(callback(&retry, owner).IsErr() && owner.readyCalls == 1);

    native::ArenaClock clock{};
    CHECK(!clock.Due(100.0) && !clock.Due(100.1));
    CHECK(clock.Due(100.25) && clock.interval == 1);
    CHECK(clock.Due(1000.0) && clock.interval == 2 && !clock.Due(1000.0));
    clock = {};
    CHECK(!clock.Due(2000.0) && !clock.interval);
    printf("iOS package mount ordering, first failure, fresh context retry and Arena cadence PASS\n");
    return 0;
}
