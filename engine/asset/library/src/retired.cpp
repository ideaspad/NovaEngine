#include "store.hpp"

namespace nova::resources::detail {

void CollectRetired(Store& store) noexcept {
    // Owner only, inside Guard. Jobs and subscriptions can keep the directory
    // alive even when none of its payloads are still in use.
    Unique<Catalog>* link = &store.retired;
    while (*link) {
        Catalog& catalog = **link;
        for (Resident& block : catalog.blocks) {
            if (!block.readers && !block.holds && block.data.size) {
                store.stats.retired -= block.data.size;
                block.data.Reset();
            }
        }
        if (Holds(store, catalog)) {
            link = &catalog.retiredNext;
            continue;
        }

        // Unlink before the source callback, leaving no chain for the
        // destructor. A reader returned on an earlier node waits one sweep.
        Unique<Catalog> removed = std::move(*link);
        *link = std::move(removed->retiredNext);
    }
}

} // namespace nova::resources::detail
