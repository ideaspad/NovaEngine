#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "runtime_app.hpp"

#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
#include "localization_server.hpp"
#include "ui_system.hpp"
#include "ui_window_stack.hpp"
#endif

namespace nova::runtime2d::test {

#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
namespace hud_fixture {
inline constexpr uint64_t kBasePropertyId = 1001u;
inline constexpr const char* kNames[]{"title_text", "level_text", "score_text", "status_text",
                                      "action_label", "locale_label", "restart_label"};
inline constexpr const char* kKeys[]{"hud.title", "hud.level", "hud.score", "hud.status.running",
                                     "hud.btn.action", "hud.btn.locale", "hud.btn.restart"};
inline constexpr size_t kCapacities[]{96u, 64u, 96u, 96u, 48u, 48u, 48u};
inline constexpr const char* kActions[]{"ui_action", "ui_locale", "ui_restart"};
inline constexpr uint32_t kActionIds[]{kUiActionPrimary, kUiActionToggleLocale, kUiActionRestart};
inline constexpr const char* kStatusKeys[]{"hud.status.paused", "hud.status.focus_lost"};
inline constexpr const char* kActionButtonIds[]{"action_btn", "locale_btn", "restart_btn"};

inline constexpr size_t kFieldCount = sizeof(kNames) / sizeof(kNames[0]);
inline constexpr size_t kActionCount = sizeof(kActions) / sizeof(kActions[0]);
inline constexpr size_t kStatusKeyCount = sizeof(kStatusKeys) / sizeof(kStatusKeys[0]);
inline constexpr size_t kActionButtonCount = sizeof(kActionButtonIds) / sizeof(kActionButtonIds[0]);

static_assert(kFieldCount == 7u, "legacy HUD field table count invariant");
static_assert(sizeof(kKeys) / sizeof(kKeys[0]) == kFieldCount, "kKeys/kNames size mismatch");
static_assert(sizeof(kCapacities) / sizeof(kCapacities[0]) == kFieldCount, "kCapacities/kNames size mismatch");
static_assert(kActionCount == 3u, "legacy HUD action table count invariant");
static_assert(sizeof(kActionIds) / sizeof(kActionIds[0]) == kActionCount, "kActionIds/kActions size mismatch");
static_assert(kStatusKeyCount == 2u, "legacy HUD status key table count invariant");
static_assert(kActionButtonCount == kActionCount, "kActionButtonIds/kActions size mismatch");

namespace detail {

[[nodiscard]] constexpr size_t CStrLength(const char* text) noexcept {
    if (text == nullptr) {
        return 0u;
    }
    size_t len = 0u;
    while (text[len] != '\0') {
        ++len;
    }
    return len;
}

[[nodiscard]] constexpr StringView MakeView(const char* text) noexcept {
    return text != nullptr ? StringView::FromBytes(text, CStrLength(text)) : StringView{};
}

[[nodiscard]] constexpr bool ViewsEqual(StringView lhs, StringView rhs) noexcept {
    if (lhs.Size() != rhs.Size()) {
        return false;
    }
    if (lhs.Size() == 0u) {
        return true;
    }
    if (lhs.Data() == nullptr || rhs.Data() == nullptr) {
        return false;
    }
    for (size_t i = 0u; i < lhs.Size(); ++i) {
        if (lhs[i] != rhs[i]) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] constexpr bool ValidateTables() noexcept {
    for (size_t i = 0u; i < kFieldCount; ++i) {
        if (kNames[i] == nullptr || kNames[i][0] == '\0' || kKeys[i] == nullptr || kKeys[i][0] == '\0' ||
            kCapacities[i] == 0u) {
            return false;
        }
        for (size_t j = 0u; j < i; ++j) {
            if (ViewsEqual(MakeView(kNames[i]), MakeView(kNames[j])) ||
                ViewsEqual(MakeView(kKeys[i]), MakeView(kKeys[j]))) {
                return false;
            }
        }
    }
    for (size_t i = 0u; i < kActionCount; ++i) {
        if (kActions[i] == nullptr || kActions[i][0] == '\0' || kActionIds[i] == 0u ||
            kActionButtonIds[i] == nullptr || kActionButtonIds[i][0] == '\0') {
            return false;
        }
        for (size_t j = 0u; j < i; ++j) {
            if (ViewsEqual(MakeView(kActions[i]), MakeView(kActions[j])) || kActionIds[i] == kActionIds[j] ||
                ViewsEqual(MakeView(kActionButtonIds[i]), MakeView(kActionButtonIds[j]))) {
                return false;
            }
        }
    }
    for (size_t i = 0u; i < kStatusKeyCount; ++i) {
        if (kStatusKeys[i] == nullptr || kStatusKeys[i][0] == '\0') {
            return false;
        }
        for (size_t j = 0u; j < i; ++j) {
            if (ViewsEqual(MakeView(kStatusKeys[i]), MakeView(kStatusKeys[j]))) {
                return false;
            }
        }
    }
    return true;
}

static_assert(ValidateTables(), "legacy HUD fixture tables must be non-null, non-empty, positive-capacity, and unique");

} // namespace detail

[[nodiscard]] constexpr StringView FieldNameAt(size_t index) noexcept {
    return index < kFieldCount ? detail::MakeView(kNames[index]) : StringView{};
}

[[nodiscard]] constexpr StringView FieldKeyAt(size_t index) noexcept {
    return index < kFieldCount ? detail::MakeView(kKeys[index]) : StringView{};
}

[[nodiscard]] constexpr size_t FieldCapacityAt(size_t index) noexcept {
    return index < kFieldCount ? kCapacities[index] : 0u;
}

[[nodiscard]] constexpr StringView ActionNameAt(size_t index) noexcept {
    return index < kActionCount ? detail::MakeView(kActions[index]) : StringView{};
}

[[nodiscard]] constexpr uint32_t ActionIdAt(size_t index) noexcept {
    return index < kActionCount ? kActionIds[index] : 0u;
}

[[nodiscard]] constexpr StringView StatusKeyAt(size_t index) noexcept {
    return index < kStatusKeyCount ? detail::MakeView(kStatusKeys[index]) : StringView{};
}

[[nodiscard]] constexpr StringView ActionButtonIdAt(size_t index) noexcept {
    return index < kActionButtonCount ? detail::MakeView(kActionButtonIds[index]) : StringView{};
}

[[nodiscard]] constexpr bool FindFieldIndexByName(StringView name, size_t& outIndex) noexcept {
    if (name.IsEmpty() || name.Data() == nullptr) {
        return false;
    }
    for (size_t i = 0u; i < kFieldCount; ++i) {
        if (detail::ViewsEqual(name, detail::MakeView(kNames[i]))) {
            outIndex = i;
            return true;
        }
    }
    return false;
}

[[nodiscard]] constexpr bool FindFieldIndexByKey(StringView key, size_t& outIndex) noexcept {
    if (key.IsEmpty() || key.Data() == nullptr) {
        return false;
    }
    for (size_t i = 0u; i < kFieldCount; ++i) {
        if (detail::ViewsEqual(key, detail::MakeView(kKeys[i]))) {
            outIndex = i;
            return true;
        }
    }
    return false;
}

[[nodiscard]] constexpr bool FindActionIndexByName(StringView actionName, size_t& outIndex) noexcept {
    if (actionName.IsEmpty() || actionName.Data() == nullptr) {
        return false;
    }
    for (size_t i = 0u; i < kActionCount; ++i) {
        if (detail::ViewsEqual(actionName, detail::MakeView(kActions[i]))) {
            outIndex = i;
            return true;
        }
    }
    return false;
}

[[nodiscard]] constexpr bool FindActionIndexById(uint32_t actionId, size_t& outIndex) noexcept {
    if (actionId == 0u) {
        return false;
    }
    for (size_t i = 0u; i < kActionCount; ++i) {
        if (kActionIds[i] == actionId) {
            outIndex = i;
            return true;
        }
    }
    return false;
}

namespace detail {

[[nodiscard]] constexpr bool VerifyLookupInvariants() noexcept {
    size_t idx = 999u;
    if (FieldNameAt(0u).IsEmpty() || !FieldNameAt(kFieldCount).IsEmpty()) {
        return false;
    }
    if (FieldKeyAt(0u).IsEmpty() || !FieldKeyAt(kFieldCount).IsEmpty()) {
        return false;
    }
    if (FieldCapacityAt(0u) == 0u || FieldCapacityAt(kFieldCount) != 0u) {
        return false;
    }
    if (ActionNameAt(0u).IsEmpty() || !ActionNameAt(kActionCount).IsEmpty()) {
        return false;
    }
    if (ActionIdAt(0u) != kUiActionPrimary || ActionIdAt(kActionCount) != 0u) {
        return false;
    }
    if (StatusKeyAt(0u).IsEmpty() || !StatusKeyAt(kStatusKeyCount).IsEmpty()) {
        return false;
    }
    if (ActionButtonIdAt(0u).IsEmpty() || !ActionButtonIdAt(kActionButtonCount).IsEmpty()) {
        return false;
    }
    if (FindFieldIndexByName(StringView{}, idx) || idx != 999u) {
        return false;
    }
    if (!FindFieldIndexByName(MakeView("restart_label"), idx) || idx != kFieldCount - 1u) {
        return false;
    }
    if (!FindFieldIndexByKey(MakeView("hud.score"), idx) || idx != 2u) {
        return false;
    }
    if (!FindActionIndexByName(MakeView("ui_locale"), idx) || idx != 1u) {
        return false;
    }
    if (FindActionIndexById(0u, idx) || !FindActionIndexById(kUiActionRestart, idx) || idx != 2u) {
        return false;
    }
    return true;
}

static_assert(VerifyLookupInvariants(), "legacy HUD lookup helper bounds/null invariants failed");

} // namespace detail

[[nodiscard]] inline Result<StringView> ResolveBoundedText(const i18n::LocalizationServer& loc,
                                                           const i18n::LocaleSnapshot* candidate, const char* key,
                                                           size_t maxBytesExclusive) noexcept {
    if (candidate == nullptr || key == nullptr || key[0] == '\0' || maxBytesExclusive == 0u) {
        return Error{ErrorCode::InvalidArgument, "test.hud", "invalid localized lookup argument", 1u};
    }
    auto match = loc.ResolveRequired(i18n::LocKey{key}, candidate);
    if (match.IsErr()) {
        return match.GetError();
    }
    if (match.Value().entry == nullptr) {
        return Error{ErrorCode::InvalidState, "test.hud", "null localized entry", 1u};
    }
    const StringView text = match.Value().entry->text.View();
    if (text.Size() > 0u && text.Data() == nullptr) {
        return Error{ErrorCode::InvalidState, "test.hud", "corrupt localized text view", 1u};
    }
    if (text.Size() >= maxBytesExclusive) {
        return Error{ErrorCode::InvalidArgument, "test.hud", "localized text too long", 1u};
    }
    return text;
}

inline Result<void> Configure(ui::UiWindowStack& stack) noexcept {
    auto result = stack.EnsureDataModel("hud");
    for (size_t i = 0u; result.IsOk() && i < kFieldCount; ++i) {
        result = stack.BindModelLocalizedText("hud", kNames[i], kKeys[i]);
    }
    for (size_t i = 0u; result.IsOk() && i < kActionCount; ++i) {
        result = stack.BindModelAction("hud", kActions[i], kActionIds[i]);
    }
    return result;
}

inline Result<void> Prepare(void*, ui::UiSystem& system, i18n::LocalizationServer& loc,
                            const i18n::LocaleSnapshot& candidate, StringView overrideRml,
                            bool faultLast, uint32_t& writes) noexcept {
    writes = 0u;
    if (!system.IsInitialized()) {
        return Error{ErrorCode::InvalidState, "test.hud", "ui system not initialized", 1u};
    }
    if (overrideRml.Size() > 0u && overrideRml.Data() == nullptr) {
        return Error{ErrorCode::InvalidArgument, "test.hud", "null override rml data", 1u};
    }
    StringView values[kFieldCount]{};
    for (size_t i = 0u; i < kFieldCount; ++i) {
        auto resolved = ResolveBoundedText(loc, &candidate, kKeys[i], kCapacities[i]);
        if (resolved.IsErr()) {
            return resolved.GetError();
        }
        values[i] = resolved.Value();
    }
    for (size_t i = 0u; i < kStatusKeyCount; ++i) {
        auto match = loc.ResolveRequired(i18n::LocKey{kStatusKeys[i]}, &candidate);
        if (match.IsErr()) {
            return match.GetError();
        }
        if (match.Value().entry == nullptr) {
            return Error{ErrorCode::InvalidState, "test.hud", "null localized status entry", 1u};
        }
    }
    auto created = system.CreateContext("candidate_hud", 1280, 720, 1.0f);
    if (created.IsErr()) {
        return created.GetError();
    }
    const auto context = created.Value();
    if (!context.IsValid()) {
        return Error{ErrorCode::InvalidState, "test.hud", "invalid candidate context", 1u};
    }
    const auto validate = [&]() noexcept -> Result<void> {
        auto step = system.SetDispatchContext(context, 1u, 1u, 1u);
        if (step.IsErr()) {
            return step;
        }
        step = system.BeginStep(context, 1u);
        if (step.IsErr()) {
            return step;
        }
        ui::UiProperty properties[kFieldCount]{};
        ui::UiBinding bindings[kFieldCount]{};
        ui::UiActionBinding actions[kActionCount]{};
        for (size_t i = 0u; i < kFieldCount; ++i) {
            const uint64_t propId = kBasePropertyId + static_cast<uint64_t>(i);
            const bool integer = faultLast && i == (kFieldCount - 1u);
            const StringView type(integer ? "Int32" : "String");
            const uint64_t guid = integer ? 0xE1000001u : 0xE2000001u;
            properties[i] = {propId, type, guid, 8u, StringView(integer ? "0" : "")};
            bindings[i] = {propId, "hud", kNames[i], type, guid,
                           integer ? ui::UiFieldType::Int32 : ui::UiFieldType::Text};
        }
        for (size_t i = 0u; i < kActionCount; ++i) {
            actions[i] = {"hud", kActions[i], kActionIds[i]};
        }
        const StringView schema("6e6f7661723264687564736368656d6176313030303030303030303030303031");
        static_assert(sizeof(defaultHudRmlBytes) > 0u, "default HUD RML fixture must be non-empty");
        const StringView rml = overrideRml.IsEmpty()
            ? StringView(reinterpret_cast<const char*>(defaultHudRmlBytes), sizeof(defaultHudRmlBytes))
            : overrideRml;
        if (rml.IsEmpty() || rml.Data() == nullptr) {
            return Error{ErrorCode::InvalidArgument, "test.hud", "empty HUD rml", 1u};
        }
        ui::UiBindingError error{};
        auto doc = system.LoadBoundDocument(context, rml, "default_hud.rml", schema, schema,
                                             Span<const ui::UiProperty>(properties, kFieldCount),
                                             Span<const ui::UiBinding>(bindings, kFieldCount),
                                             Span<const ui::UiActionBinding>(actions, kActionCount), error);
        if (doc.IsErr()) {
            return doc.GetError();
        }
        if (!doc.Value().IsValid()) {
            return Error{ErrorCode::InvalidState, "test.hud", "invalid bound HUD document", 1u};
        }
        for (size_t i = 0u; i < kFieldCount; ++i) {
            const uint64_t propId = kBasePropertyId + static_cast<uint64_t>(i);
            step = system.SetBoundText(doc.Value(), propId, values[i]);
            if (step.IsErr()) {
                return step;
            }
            ++writes;
        }
        step = system.UpdateContext(context);
        if (step.IsErr()) {
            return step;
        }
        for (size_t i = 0u; i < kActionButtonCount; ++i) {
            const auto element = system.FindElementById(context, doc.Value(), kActionButtonIds[i]);
            if (element.IsErr() || !element.Value().IsValid() || !system.IsHitTarget(element.Value())) {
                return Error{ErrorCode::InvalidState, "test.hud", "inaccessible HUD action", 1u};
            }
        }
        return Result<void>::Success();
    };
    auto result = validate();
    auto cleanup = system.DestroyContext(context);
    return result.IsErr() ? result : cleanup;
}
} // namespace hud_fixture
#endif

inline void ConfigureHud(ProjectConfig& cfg) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
    cfg.configureHud = &hud_fixture::Configure;
    cfg.prepareHudLocale = &hud_fixture::Prepare;
#else
    (void)cfg;
#endif
}

} // namespace nova::runtime2d::test
