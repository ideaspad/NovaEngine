#pragma once

#include "sprite_extractor.hpp"
#include "memory/ownership.hpp"

namespace nova::presentation::sprites {

struct SpriteExtractionStorage;

// One owner per world. Nothing here is shared by cameras or carried in a
// published SpriteFramePlan. The caller must finish reading the previous
// plan before replacing it, as with SpriteExtractor::ExtractViewport.
class SpriteExtractionScratch {
public:
    SpriteExtractionScratch() noexcept;
    ~SpriteExtractionScratch();
    SpriteExtractionScratch(SpriteExtractionScratch&&) noexcept;
    SpriteExtractionScratch& operator=(SpriteExtractionScratch&&) noexcept;
    SpriteExtractionScratch(const SpriteExtractionScratch&) = delete;
    SpriteExtractionScratch& operator=(const SpriteExtractionScratch&) = delete;

    // Reset releases spare storage, never the caller's published plan.
    void Reset() noexcept;

    [[nodiscard]] SpriteBatchSubmitResult ExtractViewport(
        const SpriteBindingCache& bindings, const ViewportExtractionDesc& viewport,
        Span<const SortingGroupDesc> sortingGroups, Span<const SpriteDrawRequest> singleRequests,
        Span<const SpriteInstancedBatchRequest> instancedBatches, AllocatorContext allocator,
        SpriteFramePlan& outPlan) noexcept;

private:
    Unique<SpriteExtractionStorage> m_storage;
};

} // namespace nova::presentation::sprites
