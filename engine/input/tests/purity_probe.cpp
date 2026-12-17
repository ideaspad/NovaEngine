#include "input.hpp"

#include <stdio.h>

int main() {
    using namespace nova::input;
    nova::HeapAllocator heap;
    {
        const ActionDef action{1};
        const InputBinding binding{1, 1, DeviceKind::Virtual, 1};
        ActionMap map;
        if (!map.Load(heap.Context(), {&action, 1}, {&binding, 1})) {
            return 1;
        }
        InputRouter router;
        if (!router.Initialize(heap.Context(), {1, 1, 0}, map)) {
            return 2;
        }
        auto device = router.Connect(DeviceKind::Virtual, 42);
        if (!device || !router.Collect({device.Value(), EventKind::Down, 1}, 44)) {
            return 3;
        }
        auto frame = router.Step(1);
        if (!frame || !frame.Value()->Find(1)->justPressed) {
            return 4;
        }
    }
    if (heap.ActiveBytes() || heap.ActiveCount()) {
        return 5;
    }
    puts("NOVA_INPUT_PURITY ok");
    return 0;
}
