#include <nova/coreclr.hpp>
#include <nova/world.hpp>

// Link the real adapters even under /OPT:REF. The test inspects this image
// but never starts it or asks the adapter to initialize the CLR.
extern "C" __declspec(dllexport) uint32_t ForceComponents(nova::world::Store* store) noexcept {
    if (store) {
        nova::world::WorldRef world{};
        return static_cast<uint32_t>(nova::world::OpenWorld(*store, world).status);
    }
    NovaLangGame game{};
    return nova::coreclr::Load({}, game).status;
}
