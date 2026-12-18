#pragma once

#include "runtime_app.hpp"

#if NOVA_RUNTIME2D_HAS_UI
#include "localization_server.hpp"
#include "ui_system.hpp"
#include "ui_window_stack.hpp"
#endif

namespace nova::runtime2d::test {

#if NOVA_RUNTIME2D_HAS_UI
namespace hud_fixture {
inline constexpr const char* kNames[]{"title_text", "level_text", "score_text", "status_text",
                                     "action_label", "locale_label", "restart_label"};
inline constexpr const char* kKeys[]{"hud.title", "hud.level", "hud.score", "hud.status.running",
                                    "hud.btn.action", "hud.btn.locale", "hud.btn.restart"};
inline constexpr const char* kActions[]{"ui_action", "ui_locale", "ui_restart"};
inline constexpr uint32_t kActionIds[]{kUiActionPrimary, kUiActionToggleLocale, kUiActionRestart};

inline Result<void> Configure(ui::UiWindowStack& stack) noexcept {
    auto result = stack.EnsureDataModel("hud");
    for (size_t i = 0u; result.IsOk() && i < 7u; ++i) {
        result = stack.BindModelLocalizedText("hud", kNames[i], kKeys[i]);
    }
    for (size_t i = 0u; result.IsOk() && i < 3u; ++i) {
        result = stack.BindModelAction("hud", kActions[i], kActionIds[i]);
    }
    return result;
}

inline Result<void> Prepare(void*, ui::UiSystem& system, i18n::LocalizationServer& loc,
                            const i18n::LocaleSnapshot& candidate, StringView overrideRml,
                            bool faultLast, uint32_t& writes) noexcept {
    writes = 0u;
    StringView values[7]{};
    constexpr size_t capacities[]{96u, 64u, 96u, 96u, 48u, 48u, 48u};
    for (size_t i = 0u; i < 7u; ++i) {
        auto match = loc.ResolveRequired(i18n::LocKey{kKeys[i]}, &candidate);
        if (match.IsErr()) {
            return match.GetError();
        }
        values[i] = match.Value().entry->text.View();
        if (values[i].Size() >= capacities[i]) {
            return Error{ErrorCode::InvalidArgument, "test.hud", "localized text too long", 1u};
        }
    }
    for (const char* key : {"hud.status.paused", "hud.status.focus_lost"}) {
        auto match = loc.ResolveRequired(i18n::LocKey{key}, &candidate);
        if (match.IsErr()) {
            return match.GetError();
        }
    }
    auto created = system.CreateContext("candidate_hud", 1280, 720, 1.0f);
    if (created.IsErr()) {
        return created.GetError();
    }
    const auto context = created.Value();
    const auto validate = [&]() noexcept -> Result<void> {
        auto step = system.SetDispatchContext(context, 1u, 1u, 1u);
        if (step.IsErr()) {
            return step;
        }
        step = system.BeginStep(context, 1u);
        if (step.IsErr()) {
            return step;
        }
        ui::UiProperty properties[7]{};
        ui::UiBinding bindings[7]{};
        ui::UiActionBinding actions[3]{};
        for (size_t i = 0u; i < 7u; ++i) {
            const bool integer = faultLast && i == 6u;
            const StringView type(integer ? "Int32" : "String");
            const uint64_t guid = integer ? 0xE1000001u : 0xE2000001u;
            properties[i] = {1001u + i, type, guid, 8u, StringView(integer ? "0" : "")};
            bindings[i] = {1001u + i, "hud", kNames[i], type, guid,
                           integer ? ui::UiFieldType::Int32 : ui::UiFieldType::Text};
        }
        for (size_t i = 0u; i < 3u; ++i) {
            actions[i] = {"hud", kActions[i], kActionIds[i]};
        }
        const StringView schema("6e6f7661723264687564736368656d6176313030303030303030303030303031");
        const StringView rml = overrideRml.IsEmpty()
            ? StringView(reinterpret_cast<const char*>(defaultHudRmlBytes), sizeof(defaultHudRmlBytes)) : overrideRml;
        ui::UiBindingError error{};
        auto doc = system.LoadBoundDocument(context, rml, "default_hud.rml", schema, schema,
                                             Span<const ui::UiProperty>(properties, 7u),
                                             Span<const ui::UiBinding>(bindings, 7u),
                                             Span<const ui::UiActionBinding>(actions, 3u), error);
        if (doc.IsErr()) {
            return doc.GetError();
        }
        for (size_t i = 0u; i < 7u; ++i) {
            step = system.SetBoundText(doc.Value(), 1001u + i, values[i]);
            if (step.IsErr()) {
                return step;
            }
            ++writes;
        }
        step = system.UpdateContext(context);
        if (step.IsErr()) {
            return step;
        }
        for (const char* id : {"action_btn", "locale_btn", "restart_btn"}) {
            const auto element = system.FindElementById(context, doc.Value(), id);
            if (element.IsErr() || !system.IsHitTarget(element.Value())) {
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
#if NOVA_RUNTIME2D_HAS_UI
    cfg.configureHud = &hud_fixture::Configure;
    cfg.prepareHudLocale = &hud_fixture::Prepare;
#else
    (void)cfg;
#endif
}

} // namespace nova::runtime2d::test
