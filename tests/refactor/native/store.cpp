#include <nova/runtime.hpp>
#if defined(RFCORE_IMPLICIT_STORE)
#include <nova/world.hpp>
#endif

// The application passes no extension. An adapter accepting a legacy World
// still links its implementation, even if no one supplies a Store at runtime.
nova::Status OpenExtension(void* extension) noexcept {
    if (!extension) {
        return nova::Status::Ok;
    }
#if defined(RFCORE_IMPLICIT_STORE)
    nova::world::WorldRef world{};
    return nova::world::OpenWorld(*static_cast<nova::world::Store*>(extension), world).status;
#else
    return nova::Status::Unsupported;
#endif
}
