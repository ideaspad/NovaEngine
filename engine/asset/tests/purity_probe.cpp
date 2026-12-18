#include "asset.hpp"

#include <stdio.h>

int main() {
    nova::HeapAllocator heap;
    {
        const auto allocator = heap.Context();
        if (nova::asset::Manifest::Parse(allocator, "{}")) {
            return 1;
        }
        nova::asset::AssetManager assets(allocator, {1, 1, 1});
        if (!assets.IsValid()) {
            return 2;
        }
        constexpr uint8_t kBlob[] = {'N', 'B', 'L', '1', 42};
        const nova::asset::Content content{1, sizeof(kBlob), nova::Fnv1a64(kBlob, sizeof(kBlob))};
        auto req = assets.Load<nova::asset::Blob>({1, nova::asset::AssetType::Blob}, content);
        if (!req || !assets.Complete(req.Value().subscription.ticket, {kBlob, sizeof(kBlob)}) ||
            !assets.Publish(req.Value().subscription.ticket)) {
            return 3;
        }
        auto lease = assets.Acquire(req.Value().handle);
        if (!lease || lease.Value().Bytes().Size() != sizeof(kBlob) || lease.Value().Bytes()[4] != 42) {
            return 4;
        }
    }
    if (heap.ActiveCount() || heap.ActiveBytes()) {
        return 5;
    }
    puts("NOVA_ASSET_PURITY ok");
    return 0;
}
