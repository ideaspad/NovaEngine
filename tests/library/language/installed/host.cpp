#include <nova/language_host.hpp>

#ifdef NOVA_LANG_HALO_VERSION
#error This consumer requires the standalone ABI
#endif

namespace {
bool IsLive(void*, uint32_t id, uint32_t generation) noexcept {
    return id == 13 && generation == 17;
}

using Visit = uint32_t(NOVA_LANG_CALL*)(const NovaLangScope*);
} // namespace

// The fixture owns one headless runtime per call. Only the borrowed scope
// crosses into the consumer. The SDK table comes from the exported real binder.
extern "C" __declspec(dllexport) uint32_t NOVA_LANG_CALL Exercise(const NovaLangApi* api, Visit visit) noexcept {
    using namespace nova;
    using namespace nova::language;
    RuntimeConfig config{};
    RuntimeToken runtime{};
    if (CreateRuntime(kRuntimeVersion, sizeof(config), &config, runtime) != Status::Ok) {
        return 10;
    }
    NovaLangScope scope{};
    uint32_t result = 0;
    if (Start(runtime) != Status::Ok) {
        result = 11;
    } else if (Attach(runtime, api, {nullptr, IsLive, nullptr, nullptr}, scope) != NOVA_LANG_OK) {
        result = 12;
    } else {
        result = visit(&scope);
    }
    if (result != 0) {
        (void)RequestStop(runtime);
    }
    if ((scope.registration && Detach(scope) != NOVA_LANG_OK) ||
        Pump(runtime) != Status::Ok || Release(runtime) != Status::Ok) {
        return 13;
    }
    return result;
}
