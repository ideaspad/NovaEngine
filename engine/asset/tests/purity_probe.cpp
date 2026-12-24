#include "asset.hpp"
#include "presentation_catalog.hpp"

#include <stdio.h>
#include <string.h>

namespace {

struct OomAllocator {
    nova::AllocatorContext inner{};
    size_t failAt = SIZE_MAX;
    size_t allocs = 0u;

    static void* Alloc(void* ctx, size_t size, size_t align) noexcept {
        auto& self = *static_cast<OomAllocator*>(ctx);
        if (self.allocs++ == self.failAt) {
            return nullptr;
        }
        return self.inner.AllocateRaw(size, align);
    }

    static bool Free(void* ctx, void* ptr, size_t size, size_t align) noexcept {
        auto& self = *static_cast<OomAllocator*>(ctx);
        return self.inner.DeallocateRaw(ptr, size, align);
    }

    nova::AllocatorContext Context() noexcept {
        return {this, &Alloc, &Free};
    }
};

void WriteU16Le(uint8_t* dst, uint16_t v) noexcept {
    dst[0] = uint8_t(v & 0xFFu);
    dst[1] = uint8_t((v >> 8u) & 0xFFu);
}

void WriteU32Le(uint8_t* dst, uint32_t v) noexcept {
    dst[0] = uint8_t(v & 0xFFu);
    dst[1] = uint8_t((v >> 8u) & 0xFFu);
    dst[2] = uint8_t((v >> 16u) & 0xFFu);
    dst[3] = uint8_t((v >> 24u) & 0xFFu);
}

void WriteU64Le(uint8_t* dst, uint64_t v) noexcept {
    WriteU32Le(dst, uint32_t(v & 0xFFFFFFFFu));
    WriteU32Le(dst + 4u, uint32_t(v >> 32u));
}

bool BuildSingleRecordCatalog(uint8_t (&outCat)[116], const uint8_t (&payload)[12]) noexcept {
    memset(outCat, 0, sizeof(outCat));
    memcpy(outCat, "NPAC", 4u);
    WriteU16Le(outCat + 4u, 1u);  // major
    WriteU16Le(outCat + 6u, 0u);  // minor
    WriteU32Le(outCat + 12u, 1u); // recordCount
    WriteU32Le(outCat + 16u, 0u); // edgeCount
    WriteU32Le(outCat + 20u, 1u); // rootCount

    uint8_t* rec = outCat + 32u;
    WriteU64Le(rec + 0u, 0x0020000000000001ull);
    WriteU32Le(rec + 8u, 0u);
    WriteU16Le(rec + 12u, uint16_t(nova::asset::CatalogKind::TextureNrg1));
    WriteU16Le(rec + 14u, 1u);
    WriteU64Le(rec + 16u, 1u);
    WriteU64Le(rec + 24u, 0u);
    WriteU32Le(rec + 32u, sizeof(payload));
    const nova::asset::Sha256Digest sha = nova::asset::ComputeSha256({payload, sizeof(payload)});
    memcpy(rec + 48u, sha.bytes, 32u);

    WriteU32Le(outCat + 112u, 0u); // root 0
    return !sha.IsZero();
}

} // namespace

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
            assets.Complete(req.Value().subscription.ticket, {kBlob, sizeof(kBlob)}).Code() !=
                nova::ErrorCode::StaleLease ||
            !assets.Publish(req.Value().subscription.ticket) ||
            assets.Publish(req.Value().subscription.ticket).Code() != nova::ErrorCode::StaleLease) {
            return 3;
        }
        auto lease = assets.Acquire(req.Value().handle);
        if (!lease || lease.Value().Bytes().Size() != sizeof(kBlob) || lease.Value().Bytes()[4] != 42) {
            return 4;
        }

        // Double-cancel, late-callback, corrupt/oversized payload, and stale-generation guards.
        auto reqCancel = assets.Load<nova::asset::Blob>({2, nova::asset::AssetType::Blob}, content);
        if (!reqCancel || !assets.Cancel(reqCancel.Value().subscription) ||
            assets.Cancel(reqCancel.Value().subscription).Code() != nova::ErrorCode::StaleLease ||
            assets.Complete(reqCancel.Value().subscription.ticket, {kBlob, sizeof(kBlob)}).Code() !=
                nova::ErrorCode::StaleLease) {
            return 6;
        }
        constexpr uint8_t kCorrupt[] = {'X', 'X', 'X', 'X', 1};
        const nova::asset::Content badSpec{1, sizeof(kCorrupt), nova::Fnv1a64(kCorrupt, sizeof(kCorrupt))};
        auto reqBad = assets.Load<nova::asset::Blob>({3, nova::asset::AssetType::Blob}, badSpec);
        if (!reqBad ||
            assets.Complete(reqBad.Value().subscription.ticket, {kCorrupt, sizeof(kCorrupt)}).Code() !=
                nova::ErrorCode::IncompatibleContent ||
            assets.PendingBytes() != 0u) {
            return 7;
        }
        // Destroy manager while a staged candidate is in flight (zero leaks).
        {
            nova::asset::AssetManager inFlight(allocator, {1, 2, 1});
            auto r = inFlight.Load<nova::asset::Blob>({4, nova::asset::AssetType::Blob}, content);
            if (!r || !inFlight.Complete(r.Value().subscription.ticket, {kBlob, sizeof(kBlob)})) {
                return 8;
            }
        }

        // PresentationCatalog & PresentationCatalogMount purity + move-state + corrupt/OOM rollback.
        constexpr uint8_t kNrg1[12] = {'N', 'R', 'G', '1', 1, 0, 1, 0, 255, 0, 0, 255};
        uint8_t npac[116]{};
        if (!BuildSingleRecordCatalog(npac, kNrg1)) {
            return 9;
        }
        if (nova::asset::PresentationCatalog::Parse(allocator, {npac, 31u}, true, sizeof(kNrg1))) {
            return 10;
        }
        auto catRes =
            nova::asset::PresentationCatalog::Parse(allocator, {npac, sizeof(npac)}, true, sizeof(kNrg1));
        if (!catRes) {
            return 11;
        }
        nova::asset::PresentationCatalog movedSrc = std::move(catRes.Value());
        nova::asset::PresentationCatalog movedDst = std::move(movedSrc);
        if (movedDst.Records().Size() != 1u || movedDst.MajorVersion() != 1u ||
            movedDst.TotalPayloadBytes() != sizeof(kNrg1) || movedDst.CatalogDigest().IsZero() ||
            movedSrc.Records().Size() != 0u || movedSrc.MajorVersion() != 0u ||
            movedSrc.MinorVersion() != 0u || movedSrc.FeatureFlags() != 0u ||
            movedSrc.TotalPayloadBytes() != 0u || !movedSrc.CatalogDigest().IsZero()) {
            return 12;
        }

        nova::asset::PresentationCatalogMount mount(allocator, 1u, 1u);
        const nova::asset::PresentationCatalog::RootRequest rootReq{0x0020000000000001ull, 0u};
        if (!mount.PrepareCandidate({npac, sizeof(npac)}, {kNrg1, sizeof(kNrg1)}, {&rootReq, 1u}) ||
            !mount.CommitCandidate() || !mount.AcquireActiveLease(rootReq.guid, rootReq.variant)) {
            return 13;
        }
        // Corrupt payload must roll back candidate and preserve active mount intact.
        uint8_t badNrg1[12];
        memcpy(badNrg1, kNrg1, sizeof(kNrg1));
        badNrg1[8] ^= 0xFFu;
        if (mount.PrepareCandidate({npac, sizeof(npac)}, {badNrg1, sizeof(badNrg1)}, {&rootReq, 1u}) ||
            mount.HasCandidate() || !mount.HasActive() || mount.ActiveLeaseCount() != 1u) {
            return 14;
        }
        // OOM rollback across catalog parse allocation points (zero leaks).
        for (size_t failAt = 0u; failAt < 8u; ++failAt) {
            OomAllocator oom{allocator, failAt, 0u};
            auto oomCat = nova::asset::PresentationCatalog::Parse(oom.Context(), {npac, sizeof(npac)}, true,
                                                                  sizeof(kNrg1));
            if (oom.allocs <= failAt) {
                break;
            }
            if (oomCat) {
                return 15;
            }
        }
    }
    if (heap.ActiveCount() || heap.ActiveBytes()) {
        return 5;
    }
    puts("NOVA_ASSET_PURITY ok");
    return 0;
}
