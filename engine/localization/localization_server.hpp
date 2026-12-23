#pragma once

// LOC-01..04: immutable locale snapshots, transactional publish with rollback,
// pointer capture invalidation, pseudo-localization/overflow detection,
// complex-text capability reporting, and preference persistence.
// Zero-STL; links only nova_foundation.

#include <foundation.hpp>

#include "locale_id.hpp"
#include "message_format.hpp"
#include "string_table.hpp"

namespace nova::i18n {

struct LocaleChangeOptions {
    bool preloadVoicePack = false;
    bool preserveUiInput = true;
};

struct LocaleSnapshot {
    LocaleId uiLocale;
    LocaleId voiceLocale;
    LocaleId regionLocale;
    uint64_t generation = 0;
    FixedArray<String, LocaleFallbackGraph::kMaxDepth + 1> uiFallbackChain{};
    uint32_t uiFallbackCount = 0;

    explicit LocaleSnapshot(AllocatorContext allocator) noexcept
        : uiLocale(allocator), voiceLocale(allocator), regionLocale(allocator) {}
    LocaleSnapshot(LocaleSnapshot&&) noexcept = default;
    LocaleSnapshot& operator=(LocaleSnapshot&&) noexcept = default;
    LocaleSnapshot(const LocaleSnapshot&) = delete;
    LocaleSnapshot& operator=(const LocaleSnapshot&) = delete;
};

// UI/layout consumer that participates in the transactional snapshot publish.
// PrepareLocale runs before the server exchanges the live snapshot; a failure
// rolls back every previously prepared consumer and leaves the old snapshot live.
// Legacy registrations promise infallible rollback and no pending checks.
// Commit must only exchange prepared data, with no allocation, reentry, input,
// notification or operation that can fail. Use the supplied snapshot throughout.
class ILocaleConsumer {
public:
    virtual ~ILocaleConsumer() = default;
    [[nodiscard]] virtual Result<void> PrepareLocale(const LocaleSnapshot& candidate,
                                                     const LocaleSnapshot& current) = 0;
    virtual void CommitLocale(const LocaleSnapshot& candidate) noexcept = 0;
    virtual void RollbackLocale(const LocaleSnapshot& previous) noexcept = 0;
    [[nodiscard]] virtual uint64_t AppliedGeneration() const noexcept = 0;
};

// Opt in through AttachCheckedConsumer. Keep ILocaleConsumer's vtable intact.
// Prepare stages privately. A failed Prepare must undo its own partial work.
// ValidateBeforeCommit pins every dependency through the no-fail exchange.
// RecoveryError reports the just-completed self-cleanup or RollbackLocale.
class ICheckedLocaleConsumer : public ILocaleConsumer {
public:
    [[nodiscard]] virtual Result<void> ValidateBeforeCommit(const LocaleSnapshot& candidate) noexcept = 0;
    [[nodiscard]] virtual Error RecoveryError() const noexcept = 0;
};

struct LocaleFailure {
    Error primary{};
    Error recovery{};
    uint64_t owner = 0;
    uint64_t recoveryOwner = 0;
    char key[StringTable::kMaxKeyBytes + 1]{};
    char locale[32]{};
    uint32_t line = 0;
};

// Borrowed until server destruction. A successful empty text is a translation.
struct LocaleMatch {
    const StringTableEntry* entry = nullptr;
    StringView locale;
    uint64_t tableVersion = 0;
};

struct LocaleCosts {
    uint64_t tableLookups = 0;
    uint64_t compilations = 0;
    uint64_t compiledHits = 0;
    uint64_t resultHits = 0;
    uint64_t resultEvictions = 0;
    uint64_t compiledEvictions = 0;
};

struct SubscriptionHandle {
    uint32_t index = UINT32_MAX;
    uint32_t generation = 0;

    [[nodiscard]] bool IsValid() const noexcept { return index != UINT32_MAX && generation != 0; }
    [[nodiscard]] bool operator==(const SubscriptionHandle& other) const noexcept {
        return index == other.index && generation == other.generation;
    }
    [[nodiscard]] bool operator!=(const SubscriptionHandle& other) const noexcept { return !(*this == other); }
};

enum class PointerReleaseResult : uint8_t {
    NoActivePress = 0,
    Clicked,
    RejectedStaleGeneration,
    RejectedPointerMismatch,
    RejectedCanceled,
};

// Single-active-pointer press/capture gate. Locale switch or layout rotation
// invalidates the active press so stale releases never click a new button.
class LocalePointerGate {
public:
    explicit LocalePointerGate(AllocatorContext allocator) noexcept
        : m_button(allocator), m_clicked(allocator) {}
    LocalePointerGate(const LocalePointerGate&) = delete;
    LocalePointerGate& operator=(const LocalePointerGate&) = delete;

    void Reset() noexcept;
    [[nodiscard]] Result<void> PointerDown(uint32_t pointerId, uint64_t interactionGeneration,
                                           StringView buttonId) noexcept;
    [[nodiscard]] PointerReleaseResult PointerUp(uint32_t pointerId, uint64_t interactionGeneration,
                                                 StringView buttonIdAtRelease) noexcept;
    bool InvalidateForGeneration(uint64_t newGeneration) noexcept;

    [[nodiscard]] bool CaptureActive() const noexcept { return m_active; }
    [[nodiscard]] uint32_t ActivePointerId() const noexcept { return m_pointerId; }
    [[nodiscard]] uint64_t ActiveGeneration() const noexcept { return m_generation; }
    [[nodiscard]] uint64_t CurrentGeneration() const noexcept { return m_currentGeneration; }
    [[nodiscard]] StringView ActiveButton() const noexcept { return m_button.View(); }
    [[nodiscard]] StringView LastClickedButton() const noexcept { return m_clicked.View(); }
    [[nodiscard]] uint64_t Cancellations() const noexcept { return m_cancellations; }
    [[nodiscard]] uint64_t AcceptedClicks() const noexcept { return m_acceptedClicks; }
    [[nodiscard]] uint64_t StaleRejects() const noexcept { return m_staleRejects; }
    [[nodiscard]] uint64_t CanceledReleaseRejects() const noexcept { return m_canceledReleaseRejects; }

private:
    String m_button;
    String m_clicked;
    bool m_active = false;
    uint32_t m_pointerId = 0;
    uint64_t m_generation = 0;
    uint64_t m_currentGeneration = 0;
    uint32_t m_canceledPointerId = 0;
    friend class LocalizationServer;
    uint64_t m_dispatchBlocked = 0; // same slot as formerly unused canceled generation
    uint64_t m_cancellations = 0;
    uint64_t m_acceptedClicks = 0;
    uint64_t m_staleRejects = 0;
    uint64_t m_canceledReleaseRejects = 0;
};

// ---- LOC-03: pseudo-localization, overflow detection, complex text caps ----
struct PseudoLocaleConfig {
    uint32_t expansionPercent = 35;
    bool brackets = true;
    bool pseudoRtl = false;
    char padChar = '~';
};

struct PseudoLocalizationReport {
    uint32_t sourceCodePoints = 0;
    uint32_t innerCodePoints = 0;
    uint32_t outputCodePoints = 0;
    uint32_t expansionPercent = 0;
    bool brackets = false;
    bool pseudoRtl = false;
};

[[nodiscard]] Result<String> PseudoLocalize(AllocatorContext allocator, StringView source,
                                            const PseudoLocaleConfig& config = {},
                                            PseudoLocalizationReport* outReport = nullptr) noexcept;

struct LayoutBound {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
};
struct TextMeasurement {
    float width = 0.0f;
    float height = 0.0f;
};
struct OverflowIssue {
    uint32_t index = 0;
    float overflowX = 0.0f;
    float overflowY = 0.0f;
};
struct OverflowReport {
    uint32_t checked = 0;
    uint32_t overflowCount = 0;
    float maxOverflowX = 0.0f;
    float maxOverflowY = 0.0f;
    FixedArray<OverflowIssue, 16> issues{};
};
[[nodiscard]] OverflowReport DetectTextOverflow(Span<const LayoutBound> bounds,
                                                Span<const TextMeasurement> measured,
                                                float epsilon = 0.01f) noexcept;

enum class CapabilityStatus : uint8_t { Supported = 0, Unsupported, Unavailable };

class IComplexTextHost {
public:
    virtual ~IComplexTextHost() = default;
    [[nodiscard]] virtual bool HasShaping() const noexcept = 0;
    [[nodiscard]] virtual bool HasBidi() const noexcept = 0;
    [[nodiscard]] virtual StringView ShapingBackend() const noexcept = 0;
    [[nodiscard]] virtual StringView BidiBackend() const noexcept = 0;
};

struct ComplexTextCapabilities {
    // Host declarations for diagnostics only. IComplexTextHost has no shaping,
    // BiDi or layout entry points. Backend names cannot certify a renderer.
    CapabilityStatus shaping = CapabilityStatus::Unavailable;
    CapabilityStatus bidi = CapabilityStatus::Unavailable;
    CapabilityStatus rtlMirroring = CapabilityStatus::Unsupported;
    char shapingBackend[40]{};
    char bidiBackend[40]{};
    bool certified = false;
};
[[nodiscard]] ComplexTextCapabilities ProbeComplexTextCapabilities(const IComplexTextHost* host = nullptr) noexcept;
// Returns UnsupportedPlatform until a callable shaping and layout path exists.
[[nodiscard]] Result<String> ShapeText(AllocatorContext allocator, StringView text,
                                       const ComplexTextCapabilities& capabilities) noexcept;

// ---- LOC-04: versioned + checksummed locale preference persistence ----
struct LocaleRestoreReport {
    bool restored = false;
    bool fallbackUsed = false;
    const char* reason = "none";
    uint64_t generation = 0;
    uint32_t preferredCount = 0;
};
[[nodiscard]] Result<String> SerializeLocalePreferenceTags(AllocatorContext allocator, StringView uiTag,
                                                           StringView voiceTag, StringView regionTag) noexcept;

class LocalizationServer {
public:
    static constexpr uint32_t kMaxTables = 16;
    static constexpr uint32_t kMaxConsumers = 8;
    static constexpr uint32_t kMaxSubscriptions = 16;

    explicit LocalizationServer(AllocatorContext allocator) noexcept;

    // Fallback graph setup (delegated to LocaleFallbackGraph).
    [[nodiscard]] Result<void> AddLocaleNode(StringView tag) noexcept;
    [[nodiscard]] Result<void> AddFallbackEdge(StringView fromTag, StringView toTag) noexcept;
    [[nodiscard]] Result<void> BuildFallbackGraph() noexcept;
    // Runtime2D's default policy is opt-in, independent of table registration order.
    // Call after registering all nodes instead of declaring custom edges.
    [[nodiscard]] Result<void> BuildProjectFallbackGraph() noexcept;
    [[nodiscard]] const LocaleFallbackGraph& FallbackGraph() const noexcept { return m_graph; }

    // LANG-01: parse and commit a string table for a locale. Parse/duplicate
    // failure never mutates already committed tables.
    [[nodiscard]] Result<void> LoadStringTable(StringView localeTag, StringView content,
                                               StringTableFormat format) noexcept;
    [[nodiscard]] bool HasStringTable(StringView localeTag) const noexcept;

    // LOC-01: transactional snapshot publish.
    [[nodiscard]] Result<void> SetActiveLocale(StringView localeTag,
                                               const LocaleChangeOptions& options = {}) noexcept;
    [[nodiscard]] Result<void> SetActiveLocales(StringView uiTag, StringView voiceTag, StringView regionTag,
                                                const LocaleChangeOptions& options = {}) noexcept;
    [[nodiscard]] const LocaleId& ActiveLocale() const noexcept;
    [[nodiscard]] Shared<const LocaleSnapshot> Snapshot() const noexcept { return m_current; }
    [[nodiscard]] uint64_t Generation() const noexcept;
    [[nodiscard]] uint64_t LayoutRevision() const noexcept { return m_layoutRevision; }
    [[nodiscard]] uint64_t InteractionGeneration() const noexcept { return m_interactionGeneration; }

    // LANG-02/LANG-03: per-key fallback lookup and formatting.
    [[nodiscard]] Result<String> Format(LocKey key, Span<const LocArg> args,
                                        const LocaleSnapshot* snapshot = nullptr) const noexcept;
    [[nodiscard]] StringView Get(LocKey key, const LocaleSnapshot* snapshot = nullptr) const noexcept;

    // Main-thread only. Reserve at request issue, complete once at the UI barrier.
    // Synchronous setters also supersede outstanding requests.
    [[nodiscard]] Result<uint64_t> BeginLocaleRequest() noexcept;
    [[nodiscard]] Result<void> CompleteLocaleRequest(uint64_t seq, StringView localeTag,
                                                      const LocaleChangeOptions& options = {}) noexcept;
    [[nodiscard]] uint64_t RequestSequence() const noexcept;
    [[nodiscard]] bool IsQuarantined() const noexcept;
    [[nodiscard]] LocaleFailure LastFailure() const noexcept;
    [[nodiscard]] LocaleCosts Costs() const noexcept;
    [[nodiscard]] Result<LocaleMatch> ResolveRequired(LocKey key,
                                                       const LocaleSnapshot* snapshot = nullptr) const noexcept;
    [[nodiscard]] Result<String> FormatRequired(LocKey key, Span<const LocArg> args,
                                                const LocaleSnapshot* snapshot = nullptr) const noexcept;
    [[nodiscard]] Result<void> AttachCheckedConsumer(uint64_t ownerHandle, ICheckedLocaleConsumer* consumer) noexcept;

    // LOC-01: consumers and subscribers.
    [[nodiscard]] Result<void> AttachConsumer(uint64_t ownerHandle, ILocaleConsumer* consumer) noexcept;
    void DetachConsumer(uint64_t ownerHandle) noexcept;
    [[nodiscard]] SubscriptionHandle Subscribe(
        uint64_t ownerHandle, Callback<void(const LocaleSnapshot& oldSnap, const LocaleSnapshot& newSnap)> callback) noexcept;
    [[nodiscard]] Result<void> Unsubscribe(SubscriptionHandle handle) noexcept;

    // LOC-02: pointer capture invalidation on locale switch / layout rotation.
    [[nodiscard]] LocalePointerGate& PointerGate() noexcept { return m_pointerGate; }
    [[nodiscard]] const LocalePointerGate& PointerGate() const noexcept { return m_pointerGate; }
    void NotifyLayoutRotation() noexcept;

    // LOC-04: preference persistence.
    [[nodiscard]] Result<String> SaveLocalePreferences() const noexcept;
    [[nodiscard]] Result<LocaleRestoreReport> RestoreLocalePreferences(StringView persisted,
                                                                       StringView fallbackLocaleTag) noexcept;

    // Diagnostics.
    [[nodiscard]] bool InDevelopmentMode() const noexcept { return m_developmentMode; }
    void SetDevelopmentMode(bool enabled) noexcept { m_developmentMode = enabled; }
    [[nodiscard]] uint64_t MissingKeyCount() const noexcept { return m_missingKeyCount; }
    [[nodiscard]] uint64_t DistinctMissingKeyCount() const noexcept { return m_distinctMissingKeyCount; }
    [[nodiscard]] uint64_t SwitchCount() const noexcept { return m_switchCount; }
    [[nodiscard]] uint64_t RollbackCount() const noexcept { return m_rollbackCount; }
    [[nodiscard]] uint64_t LayoutRotationCount() const noexcept { return m_layoutRotationCount; }

private:
    struct TableSlot {
        String tag;
        StringTable table;
        bool used = false;
    };
    struct ConsumerSlot {
        uint64_t owner = 0;
        ILocaleConsumer* consumer = nullptr;
    };
    struct SubscriptionSlot {
        uint64_t owner = 0;
        uint32_t generation = 0;
        bool active = false;
        Callback<void(const LocaleSnapshot&, const LocaleSnapshot&)> callback;
    };

    [[nodiscard]] LocaleState* State() const noexcept;
    [[nodiscard]] LocaleState* EnsureState() noexcept;
    [[nodiscard]] Result<void> CompleteLocales(uint64_t seq, StringView ui, StringView voice,
                                               StringView region) noexcept;
    [[nodiscard]] Result<LocaleMatch> Lookup(LocKey key, const LocaleSnapshot* snapshot) const noexcept;
    [[nodiscard]] Result<String> FormatMatch(LocaleMatch match, Span<const LocArg> args,
                                              const LocaleSnapshot& snapshot) const noexcept;
    [[nodiscard]] const TableSlot* FindTable(StringView canonicalTag) const noexcept;
    [[nodiscard]] TableSlot* FindTable(StringView canonicalTag) noexcept;
    [[nodiscard]] bool ChainHasTable(const Array<String>& chain) const noexcept;
    [[nodiscard]] Result<void> FillSnapshot(LocaleSnapshot& snapshot, StringView uiTag, StringView voiceTag,
                                            StringView regionTag) noexcept;
    [[nodiscard]] Result<void> PublishSnapshot(Shared<const LocaleSnapshot> candidate, uint64_t seq) noexcept;
    void RecordMissingKey(StringView key) const noexcept;
    [[nodiscard]] Result<void> ApplyFallbackLocale(StringView fallbackLocaleTag, LocaleRestoreReport& report) noexcept;

    AllocatorContext m_allocator;
    LocaleFallbackGraph m_graph;
    FixedArray<TableSlot, kMaxTables> m_tables{};
    FixedArray<ConsumerSlot, kMaxConsumers> m_consumers{};
    FixedArray<SubscriptionSlot, kMaxSubscriptions> m_subscriptions{};
    LocalePointerGate m_pointerGate;
    Shared<const LocaleSnapshot> m_current;
    uint32_t m_tableCount = 0;
    uint32_t m_consumerCount = 0;
    uint32_t m_subscriptionGeneration = 0;
    uint64_t m_layoutRevision = 0;
    uint64_t m_interactionGeneration = 0;
    uint64_t m_layoutRotationCount = 0;
    uint64_t m_switchCount = 0;
    uint64_t m_rollbackCount = 0;
    mutable uint64_t m_missingKeyCount = 0;
    mutable uint64_t m_distinctMissingKeyCount = 0;
    mutable FixedArray<String, 32> m_missingKeys{};
    mutable uint32_t m_missingKeySlots = 0;
    bool m_switching = false;
    bool m_developmentMode = true;
};

} // namespace nova::i18n
