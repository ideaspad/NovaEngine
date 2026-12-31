#pragma once

#include <stddef.h>
#include <stdint.h>

namespace nova::ui::layout {

inline constexpr uint32_t kNone = UINT32_MAX;
inline constexpr uint32_t kMaxNodes = 65536;
inline constexpr uint32_t kMaxPlacements = 256;
inline constexpr uint32_t kMaxTextBytes = 65536;
inline constexpr uint32_t kMaxNameBytes = 255;
inline constexpr float kAuto = -1.0f;
inline constexpr float kMaxExtent = 16777216.0f;

enum class Status : uint32_t {
    Ok,
    InvalidArgument,
    InvalidTree,
    InvalidAction,
    MissingResource,
    MeasureFailed,
    Capacity,
    Stale,
    NotPresented,
    Unavailable,
    Reentrant
};

struct Utf8 {
    const char* data = nullptr;
    uint32_t size = 0;
};

// All measurements at the provider boundary are in target pixels.
struct TextRequest {
    Utf8 text{};
    Utf8 family{};
    Utf8 language{};
    float fontSize = 0;
    float maxWidth = 0;
    uint32_t weight = 400;
    bool wrap = false;
};

struct TextMetrics {
    float width = 0;
    float height = 0;
    float baseline = 0;
    uint32_t lines = 0;
    uint32_t fallbacks = 0;
};

using MeasureText = Status (*)(void*, const TextRequest&, TextMetrics&) noexcept;

enum class Kind : uint32_t { Panel, Button, Text, Image, EffectSlot, Scroll, List, TextInput, Layer };
enum class Flow : uint32_t { Stack, Row, Column };
enum class Align : uint32_t { Start, Center, End, Stretch };
enum class Input : uint32_t { Pass, Block, Receive };
enum class Blend : uint32_t { Alpha, Opaque, Additive, PremultipliedAlpha };
enum class ActionSignature : uint32_t { None, Invoke };

inline constexpr uint32_t kColor = 1u << 0;
inline constexpr uint32_t kFamily = 1u << 1;
inline constexpr uint32_t kFontSize = 1u << 2;
inline constexpr uint32_t kWeight = 1u << 3;
inline constexpr uint32_t kPadding = 1u << 4;
inline constexpr uint32_t kGap = 1u << 5;
inline constexpr uint32_t kMotion = 1u << 6;
inline constexpr uint32_t kAllStyles = (1u << 7) - 1;

// Set mask bits explicitly. Zero-valued overrides differ from absent ones.
struct Style {
    uint32_t mask = 0;
    uint32_t color = 0xffffffff; // RRGGBBAA
    Utf8 family{"Segoe UI", 8};
    float fontSize = 16;
    uint32_t weight = 400;
    float padding = 0;
    float gap = 0;
    float motionMs = 0;
};

struct Source {
    uint64_t rootGuid = 0;
    uint64_t instance = 0;
    uint64_t generation = 0;
    uint64_t localId = 0;
    uint64_t component = 0;
    const uint64_t* placements = nullptr;
    uint32_t placementCount = 0;
    [[nodiscard]] bool operator==(const Source& other) const noexcept;
};

// Parent is an earlier row index, or kNone for a root. Send the forest in
// depth-first children order. Dimensions and offsets are logical units.
struct Node {
    uint32_t parent = kNone;
    Source source{};
    Kind kind = Kind::Panel;
    Flow flow = Flow::Stack;
    Align horizontal = Align::Start;
    Align vertical = Align::Start;
    Input input = Input::Pass;
    Blend blend = Blend::Alpha;
    bool clip = false;
    bool enabled = true;
    bool wrap = false;
    float x = 0;
    float y = 0;
    float width = kAuto;
    float height = kAuto;
    float minWidth = 0;
    float minHeight = 0;
    float maxWidth = kMaxExtent;
    float maxHeight = kMaxExtent;
    float opacity = 1;
    Style local{};
    Style instance{};
    Utf8 text{};
    uint64_t payload = 0; // Host image or effect binding, never dereferenced by layout.
    uint64_t action = 0;
    ActionSignature signature = ActionSignature::None;
};

struct Insets {
    float left = 0;
    float top = 0;
    float right = 0;
    float bottom = 0;
};

struct Request {
    const Node* nodes = nullptr;
    uint32_t count = 0;
    uint64_t frame = 0;
    uint64_t version = 0;
    uint64_t bindingGeneration = 0;
    uint64_t target = 1;
    uint64_t targetGeneration = 1;
    float width = 0; // Viewport and safe insets are physical pixels.
    float height = 0;
    float scale = 1;
    Insets safe{};
    Style theme{};
    Utf8 language{"zh-CN", 5};
    MeasureText measure = nullptr;
    void* context = nullptr;
};

struct Transform {
    float m00 = 1;
    float m01 = 0;
    float m02 = 0;
    float m10 = 0;
    float m11 = 1;
    float m12 = 0;
};

struct Rect {
    float x = 0;
    float y = 0;
    float width = 0;
    float height = 0;
};

struct Row {
    Source source{};
    uint32_t parent = kNone;
    Kind kind = Kind::Panel;
    Input input = Input::Pass;
    Blend blend = Blend::Alpha;
    bool enabled = true;
    uint64_t payload = 0;
    uint64_t action = 0;
    Transform transform{}; // Local logical coordinates to target pixels.
    Rect bounds{};         // Local, half-open.
    Rect clip{};           // Effective target-pixel clip, half-open.
    float opacity = 1;
    Style style{};
    uint32_t themeMask = 0; // Disjoint masks of effective layers.
    uint32_t localMask = 0;
    uint32_t instanceMask = 0;
    Utf8 text{};
    TextMetrics metrics{};
};

struct Snapshot {
    uint64_t frame = 0;
    uint64_t version = 0;
    uint64_t bindingGeneration = 0;
    uint64_t target = 0;
    uint64_t targetGeneration = 0;
    uint64_t submission = 0;
    const Row* rows = nullptr;
    uint32_t count = 0;
    Utf8 language{};
};

// Host maps actual presentation success independently of submission and readback.
struct Receipt {
    uint64_t frame = 0;
    uint64_t version = 0;
    uint64_t target = 0;
    uint64_t targetGeneration = 0;
    uint64_t submission = 0;
    bool presented = false;
};

struct Hit {
    Input input = Input::Pass;
    uint32_t row = kNone;
    uint64_t action = 0;
};

// Single owner thread, one runtime and display per service. Prepare copies
// inputs into a reusable private buffer. Candidate expires at the next
// Prepare/Present/Invalidate. Shown expires on successful Present or destruction.
class Service final {
public:
    Service() noexcept = default;
    ~Service();
    Service(const Service&) = delete;
    Service& operator=(const Service&) = delete;
    Service(Service&&) = delete;
    Service& operator=(Service&&) = delete;

    // Only successful prepares consume a version. Any new prepare discards
    // a pending candidate, including on validation failure.
    [[nodiscard]] Status Prepare(const Request& request) noexcept;
    [[nodiscard]] const Snapshot& Candidate() const noexcept;
    // Only a matching receipt consumes a candidate and submission serial.
    [[nodiscard]] Status Present(const Receipt& receipt) noexcept;
    [[nodiscard]] const Snapshot& Shown() const noexcept;
    [[nodiscard]] Hit HitTest(float x, float y) const noexcept;
    [[nodiscard]] Status Focus(uint32_t row) noexcept;
    [[nodiscard]] uint32_t Focused() const noexcept;
    // Revoke the current binding before unloading or rebinding. Old geometry
    // remains visible, but actionable hits block until a newer binding is shown.
    void Invalidate() noexcept;

private:
    struct Storage {
        void* memory = nullptr;
        size_t capacity = 0;
        Snapshot snapshot{};
    };
    [[nodiscard]] static Status Build(const Request& request, Storage& output) noexcept;

    Storage m_buffers[2]{};
    uint32_t m_active = 0;
    uint32_t m_focus = kNone;
    uint64_t m_lastVersion = 0;
    uint64_t m_lastFrame = 0;
    uint64_t m_lastSubmission = 0;
    uint64_t m_revoked = 0;
    bool m_busy = false;
};

} // namespace nova::ui::layout
