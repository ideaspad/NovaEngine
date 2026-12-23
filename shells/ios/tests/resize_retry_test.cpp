#include "resize_retry.hpp"

#include <stdio.h>

using namespace nova;

namespace {
struct Device {
    struct Token {
        uint64_t value = 2;
        bool IsValid() const noexcept { return value != 0; }
    } submitted;
    uint64_t completed = 1;
    bool lost = false;
    size_t capacity = 256;
    size_t pending = 255;
    bool IsLost() const noexcept { return lost; }
    Token LastSubmittedToken() const noexcept { return submitted; }
    uint64_t CompletedSubmissionValue() const noexcept { return completed; }
    const Device& GetDeferredDeletionQueue() const noexcept { return *this; }
    size_t Capacity() const noexcept { return capacity; }
    size_t PendingCount() const noexcept { return pending; }
};
} // namespace

#define CHECK(expr) do { if (!(expr)) { printf("failed at %d: %s\n", __LINE__, #expr); return 1; } } while (0)

int main() {
    Device d{};
    ios_host::ResizeRetry retry;
    constexpr auto full = ErrorCode::OutOfCapacity;
    CHECK(retry.WaitForDrain(d, 2, full, 1.0));
    CHECK(retry.WaitForDrain(d, 2, full, 3.9));
    CHECK(!retry.WaitForDrain(d, 2, full, 4.0));
    CHECK(!retry.WaitForDrain(d, 2, full, 4.1));
    retry.Reset();
    CHECK(retry.WaitForDrain(d, 2, full, 8.0));
    CHECK(!retry.WaitForDrain(d, 2, full, 7.0));
    CHECK(!retry.WaitForDrain(d, 2, ErrorCode::DeviceLost, 8.1));
    CHECK(!retry.WaitForDrain(d, 2, ErrorCode::InvalidState, 8.1));
    CHECK(!retry.WaitForDrain(d, 2, ErrorCode::OutOfMemory, 8.1));
    d.pending = 252;
    CHECK(!retry.WaitForDrain(d, 2, full, 8.1)); // Enough entries. Capacity failure is elsewhere.
    d.pending = 253;
    CHECK(retry.WaitForDrain(d, 2, full, 8.1));
    d.lost = true;
    CHECK(!retry.WaitForDrain(d, 2, full, 8.1));
    d.lost = false;
    d.completed = 2;
    CHECK(!retry.WaitForDrain(d, 2, full, 8.1));
    d.completed = 0;
    d.submitted.value = 0;
    CHECK(!retry.WaitForDrain(d, 2, full, 8.1));
    d.submitted.value = 1;
    d.pending = d.capacity = 3;
    CHECK(!retry.WaitForDrain(d, 2, full, 8.1));
    CHECK(!retry.WaitForDrain(d, 0, full, 8.1));
    d.pending = d.capacity = 4;
    retry.Reset();
    for (unsigned i = 0; i < 360; ++i) CHECK(retry.WaitForDrain(d, 2, full, 9.0));
    CHECK(!retry.WaitForDrain(d, 2, full, 9.0));
    puts("PASS bounded resize retry");
    return 0;
}
