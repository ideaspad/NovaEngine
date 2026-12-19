#include "geometry.hpp"

#include <stdio.h>

int main() {
    static_assert(sizeof(nova::render::Vertex2D) == 20u);
    static_assert(nova::render::geometry::kVertexStrideBytes == 20u);
    static_assert(nova::render::geometry::kDefaultMaxBatchVertices == 65535u);
    static_assert(nova::render::geometry::kDefaultMaxBatchIndices == 196605u);

    nova::HeapAllocator heap;
    nova::render::geometry::MemoryGeometrySink sink;
    const nova::Result<void> initRes = sink.Initialize(heap.Context());
    if (initRes.IsErr()) {
        return 1;
    }
    printf("P15 purity_probe OK\n");
    return 0;
}
