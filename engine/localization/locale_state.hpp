#pragma once

#include "localization_server.hpp"

namespace nova::i18n {

// Private service state lives behind StringTable's existing opaque storage.
// Slot zero owns it even before the first table is committed. No global registry,
// new public data members, or dependency on an asset/UI implementation.
struct LocaleState {
    struct Program {
        const StringTableEntry* entry = nullptr;
        uint64_t version = 0;
        Unique<CompiledMessage> message;
    };
    struct Output {
        const StringTableEntry* entry = nullptr;
        uint64_t version = 0;
        uint64_t generation = 0;
        char ui[32]{};
        char region[32]{};
        char arguments[256]{};
        size_t length = 0;
        String text;
    };
    FixedArray<Program, 32> programs{};
    FixedArray<Output, 16> outputs{};
    uint32_t nextProgram = 0;
    uint32_t nextOutput = 0;
    LocaleCosts costs{};
    LocaleFailure failure{};
    uint64_t sequence = 0;
    bool pending = false;
    bool invalidated = false;
    bool quarantined = false;
    FixedArray<ICheckedLocaleConsumer*, LocalizationServer::kMaxConsumers> checked{};
    FixedArray<uint64_t, LocalizationServer::kMaxTables> visibleFrom{};
};

} // namespace nova::i18n
