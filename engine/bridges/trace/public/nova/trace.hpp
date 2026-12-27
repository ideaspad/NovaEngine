#pragma once
#include <nova/graphics_trace.hpp>

namespace nova::trace {
inline constexpr uint32_t kMaxSites = 16;
inline constexpr uint32_t kMaxPage = 16;
enum class Capture : uint32_t { Off, Records, Pixels, Delay };
enum class Readback : uint32_t { NotRequested, Ready, Pending, Failed, Lost, Timeout };
enum class Kind : uint32_t { Scene, Direct, Ui };
enum class Source : uint32_t { Unknown, Image, Component, Attached };

struct Key {
    FrameToken frame{};
    resources::Digest buildId{};
    resources::Digest revision{};
    uint64_t mount = 0;
    resources::Digest delivery{};
    resources::Digest sourceMap{};
    uint64_t submission = 0;
    uint64_t target = 0;
    uint64_t targetGeneration = 0;
    graphics::Token token{};
    constexpr bool operator==(const Key&) const noexcept = default;
};
struct Frame {
    Key key{};
    resources::Target platform = resources::Target::None;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t records = 0;
    Status present = Status::Unavailable;
    Readback readback = Readback::NotRequested;
};

// Optional project declarations, associated by original indices, never by the texture.
struct Note {
    uint32_t view = 0;
    uint32_t span = 0;
    uint32_t item = 0;
    Kind kind = Kind::Direct;
    Source source = Source::Unknown;
    uint64_t tag = 0;
    world::ComponentRef component{};
    uint64_t field = 0;
    uint64_t opacityField = 0;
    resources::Batch batch{};
};
struct Plan {
    Capture capture = Capture::Off;
    const Note* notes = nullptr;
    uint32_t noteCount = 0;
};
struct Record {
    Note note{};
    uint32_t index = 0;
    uint32_t pass = 0;
    uint64_t viewport = 0;
    uint64_t order = 0;
    graphics::Rect clip{};
    world::Matrix transform{};
    world::DrawGroup group{};
    uint32_t rgba = 0;
    float opacity = 0;
    float depth = 0;
    resources::Key texture{};
    uint64_t localId = 0;
    uint64_t root = 0;
    uint64_t asset = 0;
    uint64_t node = 0;
    uint64_t sites[kMaxSites]{};
    uint32_t siteCount = 0;
};

struct View {
    Frame frame{};
    const Record* rows = nullptr;
    const uint8_t* pixels = nullptr;
    uint64_t bytes = 0;
};
struct Region {
    graphics::Rect area{};
    uint32_t first = 0; // Zero-based record offset in this submission.
    uint32_t limit = kMaxPage;
};
struct Page {
    uint32_t indices[kMaxPage]{};
    uint32_t count = 0;
    uint32_t next = 0;
    bool truncated = false;
};
// Original half-open readback coordinates. Geometric candidates do not prove visibility.
[[nodiscard]] Status Query(const View&, const Region&, Page&) noexcept;

struct History;
struct Limits {
    uint32_t frames = 8;
    uint32_t records = 256;      // Per submission.
    uint64_t pixels = 64 * 1024; // Bytes per submission.
};
// One per control attachment. Owner thread only.
[[nodiscard]] Status Open(RuntimeToken, const Limits&, History*&) noexcept;
void Close(History*&) noexcept;
// Save from DrawObserved. Find borrows until the next mutation. Complete a pending read once.
[[nodiscard]] Status Save(History&, const Plan&, const world::DrawFrame&, const graphics::Output&,
                          const graphics::Receipt&, Frame&) noexcept;
[[nodiscard]] Status Find(const History&, const Key&, View&) noexcept;
[[nodiscard]] Status Complete(History&, const Key&, Readback, const uint8_t* pixels, uint64_t bytes) noexcept;
void Lost(History&, uint64_t device) noexcept;
} // namespace nova::trace
