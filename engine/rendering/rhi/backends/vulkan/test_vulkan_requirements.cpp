#include "vulkan_requirements.hpp"

namespace {
using namespace nova::rhi::vulkan;

constexpr uint32_t kVersion10 = 0x00400000u;
constexpr uint32_t kVersion12 = 0x00402000u;
constexpr uint32_t kAllInstance = kInstance | kEnhancedInstance | kValidation;
constexpr uint32_t kAllDevice = kDevice | kEnhancedDevice;

constexpr Startup Begin(uint32_t loader, uint32_t available, bool validate = false) {
    Startup state{};
    state.loaderVersion = loader;
    state.CheckInstance(available, validate);
    if (state.instanceVersion) {
        state.stage = Stage::Adapters;
    }
    return state;
}

constexpr Adapter Candidate(uint32_t apiVersion, uint32_t available) {
    Adapter adapter{};
    adapter.apiVersion = apiVersion;
    adapter.available = available;
    adapter.ObserveQueue(3, true, (available & GraphicsPresent) != 0);
    return adapter;
}

constexpr bool CheckInstanceGates() {
    static_assert(MissingInstance(kInstance, false) == 0);
    static_assert(MissingInstance(kAllInstance, true) == 0);
    static_assert(MissingInstance(kInstance, true) == kValidation);
    static_assert(Begin(kVersion10, kAllInstance).stage == Stage::Loader);
    static_assert(Begin(kVersion10, kAllInstance).missingInstance == Loader11);
    static_assert(Begin(kVersion13 | (1u << 29), kAllInstance).stage == Stage::Loader);
    for (uint32_t bit = 1; bit <= Loader11; bit <<= 1) {
        if ((bit & (kInstance | kValidation)) == 0) {
            continue;
        }
        const uint32_t loader = bit == Loader11 ? kVersion10 : kVersion13;
        Startup state = Begin(loader, kAllInstance & ~bit, true);
        const auto expected = bit == Loader11 ? Stage::Loader :
                              ((bit & kInstance) ? Stage::Instance : Stage::Validation);
        state.adapterCount = 1;
        state.Record(Candidate(kVersion13, kAllDevice));
        if (state.stage != expected || state.missingInstance != bit || state.CanCreateDevice() ||
            MissingInstance(kAllInstance & ~bit, false) != (bit & kInstance)) {
            return false;
        }
        state.stage = Stage::Adapters;
        if (state.CanCreateDevice()) {
            return false;
        }
    }
    return Begin(kVersion11, kInstance).instanceVersion == kVersion11 &&
           Begin(kVersion11, kInstance | kValidation, true).instanceVersion == kVersion11;
}

constexpr bool CheckDeviceGates() {
    Adapter split = Candidate(kVersion11, kDevice & ~GraphicsPresent);
    split.ObserveQueue(0, true, false);
    split.ObserveQueue(1, false, true);
    if (split.Missing() != GraphicsPresent) {
        return false;
    }
    split.ObserveQueue(2, true, true);
    split.ObserveQueue(3, true, true);
    if (split.Missing() || split.family != 2) {
        return false;
    }
    for (uint32_t bit = 1; bit <= R8; bit <<= 1) {
        if ((bit & kDevice) == 0) {
            continue;
        }
        auto state = Begin(kVersion13, kAllInstance);
        state.adapterCount = 2;
        state.Record(Candidate(bit == Device11 ? kVersion10 : kVersion13, kAllDevice & ~bit));
        state.Record(Candidate(kVersion11, bit));
        if (state.CanCreateDevice() || state.eligible || state.adapters[0].Missing() != bit) {
            return false;
        }
        state.adapterCount = 4;
        state.Record(split);
        if (state.CanCreateDevice()) {
            return false;
        }
        state.Record(split);
        if (!state.CanCreateDevice() || state.selected != 2 || state.eligible != 2 || state.examined != 4) {
            return false;
        }
    }
    auto overflow = Begin(kVersion11, kInstance);
    overflow.adapterCount = Startup::kMaxAdapters + 1;
    for (uint32_t i = 0; i < overflow.adapterCount; ++i) {
        overflow.Record(split);
    }
    return !overflow.CanCreateDevice();
}

constexpr bool CheckTierSelection() {
    constexpr uint32_t versions[] = {kVersion11, kVersion12, kVersion13, kVersion13 + 260u, 0x00404000u};
    for (uint32_t loader : versions) {
        for (uint32_t driver : versions) {
            auto state = Begin(loader, kAllInstance);
            state.adapterCount = 1;
            state.Record(Candidate(driver, kAllDevice));
            const bool enhanced = loader >= kVersion13 && driver >= kVersion13;
            if (!state.CanCreateDevice() || state.enhanced != enhanced ||
                state.enabledVersion != (enhanced ? kVersion13 : kVersion11) ||
                state.loaderVersion != loader || state.adapters[0].apiVersion != driver) {
                return false;
            }
        }
    }
    for (uint32_t bit = 1; bit <= Timeline; bit <<= 1) {
        if ((bit & (kEnhancedInstance | kEnhancedDevice)) == 0) {
            continue;
        }
        auto state = Begin(bit == Loader13 ? kVersion12 : kVersion13, kAllInstance & ~bit);
        state.adapterCount = 1;
        state.Record(Candidate(bit == Device13 ? kVersion12 : kVersion13, kAllDevice & ~bit));
        if (!state.CanCreateDevice() || state.enhanced || state.enabledVersion != kVersion11 ||
            state.adapters[0].MissingEnhanced() != (bit & kEnhancedDevice)) {
            return false;
        }
    }
    auto state = Begin(kVersion13, kAllInstance);
    state.adapterCount = 2;
    state.Record(Candidate(kVersion13, kAllDevice & ~Timeline));
    state.Record(Candidate(kVersion13, kAllDevice & ~PresentFences));
    if (!state.CanCreateDevice() || state.enhanced || state.selected != 0) {
        return false;
    }
    state.adapterCount = 5;
    state.Record(Candidate(kVersion13, kAllDevice));
    state.Record(Candidate(kVersion11, kDevice));
    state.Record(Candidate(kVersion13, kAllDevice));
    return state.CanCreateDevice() && state.enhanced && state.selected == 2 && state.eligible == 5;
}

static_assert(CheckInstanceGates());
static_assert(CheckDeviceGates());
static_assert(CheckTierSelection());
} // namespace

int main() {
    return CheckInstanceGates() && CheckDeviceGates() && CheckTierSelection() ? 0 : 1;
}
