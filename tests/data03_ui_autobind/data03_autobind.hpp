#pragma once

#include <stddef.h>
#include <stdint.h>

#include "das_bindings.hpp"
#include "sequence/error.hpp"
#include "text/string_view.hpp"
#include "ui_system.hpp"

namespace nova::data03 {

inline constexpr uint32_t kActionIdClaimGold = 3001u;

enum class AutoBindFieldKind : uint8_t {
    Unknown = 0,
    Int32 = 1,
    Bool = 2,
    Text = 3,
};

struct PanelBindingSpec {
    StringView panelId{};
    StringView fieldName{};
    uint64_t stableFieldId = 0u;
    AutoBindFieldKind expectedKind = AutoBindFieldKind::Unknown;
};

struct ActionBindingSpec {
    StringView buttonId{};
    StringView methodName{};
    uint32_t actionId = 0u;
};

struct AutoBindErrorRecord {
    ErrorCode code = ErrorCode::Ok;
    uint64_t stableFieldId = 0u;
    ui::UiFixedText<64> targetName{};
    ui::UiFixedText<128> message{};
};

struct AutoBindState {
    int32_t score = 1789;
    int32_t gold = 50;
    int32_t clicks = 0;
    ui::UiFixedText<64> statusLabel{};
    bool bonusActive = false;
};

// The caller owns only the HUD mapping and the signature expected by these two RML documents.
// UiSystem owns registration, validation, subscription fan-out and document generation checks.
class GeneratedUiAutoBinder {
public:
    static constexpr const char* kSchemaSha =
        "0d073c47c04fa399bedc78980e03daa09def696b01c68d4bb0ad61f16b0264d2";
    static constexpr uint64_t kSigned32 = UINT64_C(0xE1000001);

    [[nodiscard]] bool ReadGeneratedTable() noexcept {
        namespace gen = ::nova::generated::das_bindings;
        static_assert(gen::kTypeCount == 1u);
        const gen::TypeBinding& type = gen::kTypes[0];
        if (type.property_count != 5u || type.method_count != 1u || type.methods[0] == nullptr) {
            return false;
        }
        const gen::MethodBinding& method = *type.methods[0];
        if (method.type_guid != type.type_guid || StringView(method.name) != "ClaimGold" ||
            StringView(method.return_type) != "Int64" || method.return_type_guid != 0u ||
            !method.has_side_effects || method.required_params != 0u || method.param_count != 1u ||
            method.parameters == nullptr) {
            return false;
        }
        const gen::ParameterBinding& param = method.parameters[0];
        if (StringView(param.type_name) != "Int64" || param.exact_type_guid != 0u ||
            param.enum_type_guid != 0u || param.mutable_ref || StringView(param.default_repr) != "25") {
            return false;
        }
        for (uint32_t i = 0u; i < type.property_count; ++i) {
            const gen::PropertyBinding& p = type.properties[i];
            m_properties[i] = {p.stable_field_id, p.type_name, p.exact_type_guid, p.flags, p.default_repr};
        }
        m_action = {"hud_right", method.name, kActionIdClaimGold};
        return true;
    }

    [[nodiscard]] Result<ui::UiDocumentHandle> MountLeft(ui::UiSystem& system, ui::UiContextHandle ctx,
                                                         StringView rml) const noexcept {
        const ui::UiBinding bindings[] = {
            {Fields::kScore, "hud_left", "score", "Int64", kSigned32, ui::UiFieldType::Int32},
            {Fields::kScore, "hud_left", "mirror", "Int64", kSigned32, ui::UiFieldType::Int32},
        };
        ui::UiBindingError error{};
        return system.LoadBoundDocument(ctx, rml, "data03_left.rml", kSchemaSha,
            generated::das_bindings::kApiSchemaSha256, {m_properties, 5u}, {bindings, 2u}, {}, error);
    }

    [[nodiscard]] Result<ui::UiDocumentHandle> MountRight(ui::UiSystem& system, ui::UiContextHandle ctx,
                                                          StringView rml, StringView document) const noexcept {
        ui::UiBindingError error{};
        return system.LoadBoundDocument(ctx, rml, document, kSchemaSha, generated::das_bindings::kApiSchemaSha256,
                                         {m_properties, 5u}, {m_right, 4u}, {&m_action, 1u}, error);
    }

    // Each failure must identify the offending document (and variable or callback for field errors).
    // MountRight will reuse this exact candidate context after all rejections.
    [[nodiscard]] uint32_t RejectIncompatibleTables(ui::UiSystem& system, ui::UiContextHandle ctx,
                                                    StringView rml) const noexcept {
        const StringView source("invalid_right.rml");
        uint32_t rejected = 0u;
        constexpr ErrorCode codes[] = {
            ErrorCode::NotFound, ErrorCode::IncompatibleContent, ErrorCode::IncompatibleContent,
            ErrorCode::DuplicateKey, ErrorCode::DuplicateKey, ErrorCode::VersionMismatch,
            ErrorCode::IncompatibleContent, ErrorCode::IncompatibleContent,
        };
        for (uint32_t test = 0u; test < sizeof(codes) / sizeof(codes[0]); ++test) {
            ui::UiProperty properties[5]{};
            for (size_t i = 0u; i < 5u; ++i) {
                properties[i] = m_properties[i];
            }
            ui::UiBinding bindings[] = {m_right[0], m_right[1], m_right[2], m_right[3]};
            const ui::UiActionBinding actions[] = {m_action, m_action};
            StringView expected = kSchemaSha;
            StringView field = "gold";
            size_t actionCount = 1u;
            switch (test) {
                case 0u: bindings[0].id = 9999u; break;
                case 1u: bindings[0].typeName = "Bool"; break;
                case 2u: bindings[0].exactTypeGuid = UINT64_C(0xE1000002); break;
                case 3u: bindings[1].variable = field; break;
                case 4u: actionCount = 2u; field = "ClaimGold"; break;
                case 5u:
                    expected = "0d073c47c04fa399bedc78980e03daa09def696b01c68d4bb0ad61f16b0264d3";
                    break;
                case 6u:
                case 7u:
                    for (ui::UiProperty& p : properties) {
                        if (p.id == bindings[0].id) {
                            if (test == 6u) {
                                p.flags &= ~(1u << 3);
                            } else {
                                p.defaultRepr = "2147483648";
                            }
                        }
                    }
                    break;
            }
            ui::UiBindingError error{};
            const auto result = system.LoadBoundDocument(ctx, rml, source, expected,
                generated::das_bindings::kApiSchemaSha256, {properties, 5u}, {bindings, 4u},
                {actions, actionCount}, error);
            if (result.Code() == codes[test] && error.document.Equals(source) &&
                (test == 5u || error.field.Equals(field))) {
                ++rejected;
            } else {
                printf("C15 rejection %u code=%u document=%s field=%s\n", test,
                       static_cast<unsigned>(result.Code()), error.document.CStr(), error.field.CStr());
            }
        }
        return rejected;
    }

    [[nodiscard]] Result<void> ValidatePanelBindingSpec(const PanelBindingSpec& spec,
                                                        AutoBindErrorRecord* outErr = nullptr) noexcept {
        const auto& type = generated::das_bindings::kTypes[0];
        for (uint32_t i = 0u; i < type.property_count; ++i) {
            const auto& prop = type.properties[i];
            if (StringView(prop.name) != spec.fieldName) {
                continue;
            }
            if (prop.stable_field_id != spec.stableFieldId) {
                return RecordAndFail(ErrorCode::VersionMismatch, spec.stableFieldId, spec.fieldName,
                                     "stableFieldId conflict", 12u, outErr);
            }
            const StringView typeName(prop.type_name);
            const bool matches =
                (spec.expectedKind == AutoBindFieldKind::Int32 && typeName == "Int64" &&
                 prop.exact_type_guid == kSigned32) ||
                (spec.expectedKind == AutoBindFieldKind::Bool && typeName == "Bool") ||
                (spec.expectedKind == AutoBindFieldKind::Text && typeName == "String");
            if (!matches) {
                return RecordAndFail(ErrorCode::InvalidArgument, spec.stableFieldId, spec.fieldName,
                                     "field type conflict", 13u, outErr);
            }
            return Result<void>::Success();
        }
        return RecordAndFail(ErrorCode::NotFound, spec.stableFieldId, spec.fieldName, "missing field", 11u, outErr);
    }

    [[nodiscard]] Result<void> ValidateActionBindingSpec(const ActionBindingSpec& spec,
                                                         AutoBindErrorRecord* outErr = nullptr) noexcept {
        if (spec.methodName != m_action.callback || spec.actionId != m_action.actionId) {
            return RecordAndFail(ErrorCode::NotFound, 0u, spec.methodName, "missing action", 21u, outErr);
        }
        return Result<void>::Success();
    }

    [[nodiscard]] uint32_t RejectedBadBindings() const noexcept { return m_rejectedCount; }

    [[nodiscard]] Result<void> CheckWrite(Result<void> result, uint64_t id, AutoBindErrorRecord& error) noexcept {
        if (result.IsErr()) {
            return RecordAndFail(result.Code(), id, "write", "typed stable field write rejected", 30u, &error);
        }
        return result;
    }

private:
    [[nodiscard]] Result<void> RecordAndFail(ErrorCode code, uint64_t fieldId, StringView name, const char* msg,
                                             uint32_t pos, AutoBindErrorRecord* outErr) noexcept {
        ++m_rejectedCount;
        if (outErr != nullptr) {
            outErr->code = code;
            outErr->stableFieldId = fieldId;
            outErr->targetName.Assign(name);
            outErr->message.Assign(StringView(msg));
        }
        return Result<void>::Failure(Error{code, "DATA03.AutoBind", msg, pos});
    }

    using Fields = generated::das_bindings::HudBindStateFieldIds;
    ui::UiProperty m_properties[5]{};
    ui::UiActionBinding m_action{};
    const ui::UiBinding m_right[4]{
        {Fields::kGold, "hud_right", "gold", "Int64", kSigned32, ui::UiFieldType::Int32},
        {Fields::kClicks, "hud_right", "clicks", "Int64", kSigned32, ui::UiFieldType::Int32},
        {Fields::kStatusLabel, "hud_right", "status_label", "String", 0u, ui::UiFieldType::Text},
        {Fields::kBonusActive, "hud_right", "bonus_active", "Bool", 0u, ui::UiFieldType::Bool},
    };
    uint32_t m_rejectedCount = 0u;
};

} // namespace nova::data03
