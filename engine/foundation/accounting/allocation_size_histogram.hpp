#pragma once

#include <limits>
#include <stddef.h>
#include <stdint.h>

namespace nova {

// Power-of-two size-class buckets for zero-allocation residency attribution.
// Bucket boundaries: <=64B, <=256B, <=1KB, <=4KB, <=16KB, <=64KB, <=256KB, >256KB.
enum class AllocationSizeBucket : uint8_t {
    UpTo64B = 0,
    UpTo256B = 1,
    UpTo1KB = 2,
    UpTo4KB = 3,
    UpTo16KB = 4,
    UpTo64KB = 5,
    UpTo256KB = 6,
    Over256KB = 7,
    Count = 8,
};

struct AllocationSizeBucketStats {
    uint64_t activeBytes = 0;
    uint64_t peakActiveBytes = 0;
    uint64_t liveAllocations = 0;
    uint64_t peakLiveAllocations = 0;
    uint64_t totalAllocOps = 0;
    uint64_t totalFreeOps = 0;
};

// Fixed-capacity, zero-allocation size-class histogram.
// Checked arithmetic rejects overflow/underflow without mutating existing state.
// High-watermarks persist after frees until explicitly Reset().
struct AllocationSizeHistogram {
    static constexpr size_t kBucketCount = static_cast<size_t>(AllocationSizeBucket::Count);
    static constexpr uint64_t kBucketUpperBounds[kBucketCount - 1] = {
        UINT64_C(64),
        UINT64_C(256),
        UINT64_C(1024),
        UINT64_C(4096),
        UINT64_C(16384),
        UINT64_C(65536),
        UINT64_C(262144),
    };

    AllocationSizeBucketStats buckets[kBucketCount]{};

    [[nodiscard]] static constexpr size_t BucketIndexForSize(uint64_t sizeBytes) noexcept {
        if (sizeBytes <= UINT64_C(64)) {
            return static_cast<size_t>(AllocationSizeBucket::UpTo64B);
        }
        if (sizeBytes <= UINT64_C(256)) {
            return static_cast<size_t>(AllocationSizeBucket::UpTo256B);
        }
        if (sizeBytes <= UINT64_C(1024)) {
            return static_cast<size_t>(AllocationSizeBucket::UpTo1KB);
        }
        if (sizeBytes <= UINT64_C(4096)) {
            return static_cast<size_t>(AllocationSizeBucket::UpTo4KB);
        }
        if (sizeBytes <= UINT64_C(16384)) {
            return static_cast<size_t>(AllocationSizeBucket::UpTo16KB);
        }
        if (sizeBytes <= UINT64_C(65536)) {
            return static_cast<size_t>(AllocationSizeBucket::UpTo64KB);
        }
        if (sizeBytes <= UINT64_C(262144)) {
            return static_cast<size_t>(AllocationSizeBucket::UpTo256KB);
        }
        return static_cast<size_t>(AllocationSizeBucket::Over256KB);
    }

    [[nodiscard]] static constexpr const char* BucketLabel(size_t index) noexcept {
        switch (index) {
        case 0:
            return "<=64B";
        case 1:
            return "<=256B";
        case 2:
            return "<=1KB";
        case 3:
            return "<=4KB";
        case 4:
            return "<=16KB";
        case 5:
            return "<=64KB";
        case 6:
            return "<=256KB";
        case 7:
            return ">256KB";
        default:
            return "";
        }
    }

    [[nodiscard]] static constexpr const char* BucketLabel(AllocationSizeBucket bucket) noexcept {
        return BucketLabel(static_cast<size_t>(bucket));
    }

    [[nodiscard]] bool CanRecordAllocate(uint64_t sizeBytes) const noexcept {
        const AllocationSizeBucketStats& stats = buckets[BucketIndexForSize(sizeBytes)];
        return sizeBytes <= std::numeric_limits<uint64_t>::max() - stats.activeBytes &&
               stats.liveAllocations != std::numeric_limits<uint64_t>::max() &&
               stats.totalAllocOps != std::numeric_limits<uint64_t>::max();
    }

    [[nodiscard]] bool CanRecordFree(uint64_t sizeBytes) const noexcept {
        const AllocationSizeBucketStats& stats = buckets[BucketIndexForSize(sizeBytes)];
        return stats.activeBytes >= sizeBytes && stats.liveAllocations > 0u &&
               stats.totalFreeOps != std::numeric_limits<uint64_t>::max();
    }

    [[nodiscard]] bool RecordAllocate(uint64_t sizeBytes) noexcept {
        if (!CanRecordAllocate(sizeBytes)) {
            return false;
        }
        AllocationSizeBucketStats& stats = buckets[BucketIndexForSize(sizeBytes)];
        stats.activeBytes += sizeBytes;
        ++stats.liveAllocations;
        ++stats.totalAllocOps;
        if (stats.activeBytes > stats.peakActiveBytes) {
            stats.peakActiveBytes = stats.activeBytes;
        }
        if (stats.liveAllocations > stats.peakLiveAllocations) {
            stats.peakLiveAllocations = stats.liveAllocations;
        }
        return true;
    }

    [[nodiscard]] bool RecordFree(uint64_t sizeBytes) noexcept {
        if (!CanRecordFree(sizeBytes)) {
            return false;
        }
        AllocationSizeBucketStats& stats = buckets[BucketIndexForSize(sizeBytes)];
        stats.activeBytes -= sizeBytes;
        --stats.liveAllocations;
        ++stats.totalFreeOps;
        return true;
    }

    [[nodiscard]] const AllocationSizeBucketStats& Bucket(size_t index) const noexcept {
        static constexpr AllocationSizeBucketStats kEmpty{};
        return index < kBucketCount ? buckets[index] : kEmpty;
    }

    [[nodiscard]] const AllocationSizeBucketStats& Bucket(AllocationSizeBucket bucket) const noexcept {
        return Bucket(static_cast<size_t>(bucket));
    }

    [[nodiscard]] uint64_t TotalActiveBytes() const noexcept {
        uint64_t total = 0;
        for (size_t i = 0; i < kBucketCount; ++i) {
            total += buckets[i].activeBytes;
        }
        return total;
    }

    [[nodiscard]] uint64_t TotalLiveAllocations() const noexcept {
        uint64_t total = 0;
        for (size_t i = 0; i < kBucketCount; ++i) {
            total += buckets[i].liveAllocations;
        }
        return total;
    }

    [[nodiscard]] uint64_t TotalAllocOps() const noexcept {
        uint64_t total = 0;
        for (size_t i = 0; i < kBucketCount; ++i) {
            total += buckets[i].totalAllocOps;
        }
        return total;
    }

    [[nodiscard]] uint64_t TotalFreeOps() const noexcept {
        uint64_t total = 0;
        for (size_t i = 0; i < kBucketCount; ++i) {
            total += buckets[i].totalFreeOps;
        }
        return total;
    }

    void Reset() noexcept {
        for (size_t i = 0; i < kBucketCount; ++i) {
            buckets[i] = AllocationSizeBucketStats{};
        }
    }
};

static_assert(AllocationSizeHistogram::kBucketCount == 8u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(0u) == 0u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(1u) == 0u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(64u) == 0u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(65u) == 1u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(256u) == 1u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(257u) == 2u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(1024u) == 2u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(1025u) == 3u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(4096u) == 3u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(4097u) == 4u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(16384u) == 4u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(16385u) == 5u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(65536u) == 5u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(65537u) == 6u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(262144u) == 6u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(262145u) == 7u);
static_assert(AllocationSizeHistogram::BucketIndexForSize(UINT64_MAX) == 7u);

} // namespace nova
