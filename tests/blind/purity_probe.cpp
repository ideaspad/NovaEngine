#include "ai_probe.hpp"
#include <stdio.h>
using namespace nova;
using namespace nova::probe;
int main() {
    HeapAllocator heap;
    {
        LocalProbe app;
        if (!app.Open(heap.Context(), {9, 10}, 42) || !app.StepHeadless({9, 1, 1}, 1).ok ||
            !app.InspectSceneJson({9, 1, 2})) {
            return 1;
        }
    }
    if (heap.ActiveCount() || heap.ActiveBytes()) {
        return 2;
    }
    puts("PURITY leaks=0");
    return 0;
}
