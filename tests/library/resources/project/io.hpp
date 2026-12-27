#pragma once

#include <nova/resources.hpp>

#include <atomic>

namespace sample {

struct Counts {
    uint64_t sizes = 0;
    uint64_t reads = 0;
    uint64_t bytes = 0;
};

// Keep at a stable address until every worker returns and the last source is released.
// Configure callbacks before use. They run without a sample lock on the calling thread.
struct Files {
    using File = nova::resources::File;

    Files() noexcept = default;
    ~Files() noexcept;
    Files(const Files&) = delete;
    Files& operator=(const Files&) = delete;

    [[nodiscard]] Counts Count(File file) const noexcept;

    std::atomic<uint32_t> refs{0};
    std::atomic<uint32_t> retains{0};
    std::atomic<uint32_t> releases{0};
    std::atomic<uint32_t> cancels{0};
    std::atomic<uint64_t> cancelledJob{0};

    // None disables an injection. An exact byte offset selects only its enclosing read.
    std::atomic<bool> failRetain{false};
    std::atomic<File> missing{File::None};
    std::atomic<File> trailing{File::None}; // Report one additional byte in size only.
    std::atomic<File> shortRead{File::None};
    std::atomic<File> corrupt{File::None};
    std::atomic<File> failRead{File::None};
    std::atomic<uint64_t> at{UINT64_MAX};

    void* hookContext = nullptr;
    void (*beforeRead)(void*, File, uint64_t job, uint64_t offset, uint32_t count) noexcept = nullptr;
    void (*onCancel)(void*, uint64_t job) noexcept = nullptr;

private:
    struct Counter {
        std::atomic<uint64_t> sizes{0};
        std::atomic<uint64_t> reads{0};
        std::atomic<uint64_t> bytes{0};
    };
    Counter m_counts[5]{};
#if defined(_WIN32)
    using PathChar = wchar_t;
#else
    using PathChar = char;
#endif
    PathChar* m_paths[5]{};
    friend struct FileAccess;
};

// Six strings: UTF-8 directory, target, profile, ABI, compatibility hash, delivery hash.
// No file is opened here. Check argc before passing argv + 1 (or a later group).
[[nodiscard]] bool Parse(const char* const* args, Files& files, nova::resources::MountInput& out) noexcept;

// Match the project component declarations installed with this sample.
[[nodiscard]] bool Supports(void*, uint64_t typeGuid, const nova::resources::FieldSpec* fields,
                            uint32_t count) noexcept;

} // namespace sample
