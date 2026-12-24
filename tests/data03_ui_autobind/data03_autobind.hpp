#pragma once

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "das_bindings.hpp"
#include "memory/allocator.hpp"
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
        const StringView sha(gen::kApiSchemaSha256);
        if (sha != StringView(kSchemaSha) || sha.Size() != 64u) {
            return false;
        }
        const gen::TypeBinding& type = gen::kTypes[0];
        if (type.property_count != 5u || type.method_count != 1u || type.methods[0] == nullptr ||
            type.properties == nullptr) {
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
        uint32_t expectedFieldMask = 0u;
        for (uint32_t i = 0u; i < type.property_count; ++i) {
            const gen::PropertyBinding& p = type.properties[i];
            if (p.stable_field_id == 0u || p.name == nullptr || StringView(p.name).IsEmpty() ||
                p.type_name == nullptr || StringView(p.type_name).IsEmpty() || p.default_repr == nullptr ||
                (p.flags & (1u << 3)) == 0u) {
                return false;
            }
            for (uint32_t j = 0u; j < i; ++j) {
                if (type.properties[j].stable_field_id == p.stable_field_id ||
                    StringView(type.properties[j].name) == StringView(p.name)) {
                    return false;
                }
            }
            if (p.stable_field_id == Fields::kScore) expectedFieldMask |= 1u << 0u;
            if (p.stable_field_id == Fields::kGold) expectedFieldMask |= 1u << 1u;
            if (p.stable_field_id == Fields::kClicks) expectedFieldMask |= 1u << 2u;
            if (p.stable_field_id == Fields::kStatusLabel) expectedFieldMask |= 1u << 3u;
            if (p.stable_field_id == Fields::kBonusActive) expectedFieldMask |= 1u << 4u;
            m_properties[i] = {p.stable_field_id, p.type_name, p.exact_type_guid, p.flags, p.default_repr};
        }
        if (expectedFieldMask != 0x1Fu) {
            return false;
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
        if (!VerifyExtendedTableAndSlotGuards(system, ctx, rml)) {
            return 0u;
        }
        return rejected;
    }

    // Extended corrupt/duplicate field rejection, stale SetBound* guards, and
    // UiVirtualizedListController stale bindGeneration / tail-slot / 0-leak verification (R9-UI-DATA03).
    [[nodiscard]]
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((noinline))
#endif
    bool VerifyExtendedTableAndSlotGuards(ui::UiSystem& system, ui::UiContextHandle ctx,
                                                        StringView rml) const noexcept {
        uint32_t failures = 0u;
        auto expect = [&](bool cond, const char* label) noexcept {
            if (!cond) {
                ++failures;
                printf("FAIL [DATA03.AutoBind.Ext] %s\n", label);
            }
        };

        const StringView source("invalid_ext.rml");
        const StringView actualSha(generated::das_bindings::kApiSchemaSha256);

        // 1. Corrupt/duplicate property & binding table guards on LoadBoundDocument (candidate ctx stays clean).
        {
            ui::UiProperty dupProps[6]{};
            for (size_t i = 0u; i < 5u; ++i) dupProps[i] = m_properties[i];
            dupProps[5] = m_properties[1]; // duplicate kGold property id
            ui::UiBindingError err{};
            const auto rDupProp = system.LoadBoundDocument(
                ctx, rml, source, kSchemaSha, actualSha, {dupProps, 6u}, {m_right, 4u}, {&m_action, 1u}, err);
            expect(rDupProp.Code() == ErrorCode::DuplicateKey && err.document.Equals(source) &&
                       err.field.Equals("gold"),
                   "reject duplicate property id in UiProperty span");
        }
        {
            ui::UiBinding badBind[4] = {m_right[0], m_right[1], m_right[2], m_right[3]};
            badBind[0].id = 0u;
            ui::UiBindingError err{};
            expect(system.LoadBoundDocument(ctx, rml, source, kSchemaSha, actualSha, {m_properties, 5u}, {badBind, 4u},
                                            {&m_action, 1u}, err)
                           .Code() == ErrorCode::InvalidArgument,
                   "reject zero binding id");

            badBind[0] = m_right[0];
            badBind[0].model = StringView();
            expect(system.LoadBoundDocument(ctx, rml, source, kSchemaSha, actualSha, {m_properties, 5u}, {badBind, 4u},
                                            {&m_action, 1u}, err)
                           .Code() == ErrorCode::InvalidArgument,
                   "reject empty binding model");

            badBind[0] = m_right[0];
            badBind[0].variable = StringView("\xFF\xFE", 2u);
            expect(system.LoadBoundDocument(ctx, rml, source, kSchemaSha, actualSha, {m_properties, 5u}, {badBind, 4u},
                                            {&m_action, 1u}, err)
                           .Code() == ErrorCode::InvalidArgument,
                   "reject invalid UTF-8 binding variable");
        }
        {
            // Action callback colliding with variable name, duplicate actionId, and zero actionId.
            ui::UiBindingError err{};
            const ui::UiActionBinding collideAction{"hud_right", "gold", kActionIdClaimGold};
            const auto rCollide = system.LoadBoundDocument(ctx, rml, source, kSchemaSha, actualSha, {m_properties, 5u},
                                                           {m_right, 4u}, {&collideAction, 1u}, err);
            expect(rCollide.Code() == ErrorCode::DuplicateKey && err.field.Equals("gold"),
                   "reject action callback colliding with bound variable");

            const ui::UiActionBinding dupActionId[2] = {
                {"hud_right", "ClaimGold", kActionIdClaimGold},
                {"hud_right", "ClaimOther", kActionIdClaimGold},
            };
            expect(system.LoadBoundDocument(ctx, rml, source, kSchemaSha, actualSha, {m_properties, 5u}, {m_right, 4u},
                                            {dupActionId, 2u}, err)
                           .Code() == ErrorCode::DuplicateKey,
                   "reject duplicate actionId across callbacks");

            const ui::UiActionBinding zeroAction{"hud_right", "ClaimGold", 0u};
            expect(system.LoadBoundDocument(ctx, rml, source, kSchemaSha, actualSha, {m_properties, 5u}, {m_right, 4u},
                                            {&zeroAction, 1u}, err)
                           .Code() == ErrorCode::InvalidArgument,
                   "reject zero actionId");
        }
        {
            // Non-hex / short schema digest & invalid context handle.
            ui::UiBindingError err{};
            const StringView badHex("zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz");
            expect(system.LoadBoundDocument(ctx, rml, source, badHex, badHex, {m_properties, 5u}, {m_right, 4u},
                                            {&m_action, 1u}, err)
                           .Code() == ErrorCode::VersionMismatch,
                   "reject non-hex schema digest");
            expect(system.LoadBoundDocument(ctx, rml, source, "0d07", "0d07", {m_properties, 5u}, {m_right, 4u},
                                            {&m_action, 1u}, err)
                           .Code() == ErrorCode::VersionMismatch,
                   "reject short schema digest");
            expect(system.LoadBoundDocument(ui::UiContextHandle{}, rml, source, kSchemaSha, actualSha,
                                            {m_properties, 5u}, {m_right, 4u}, {&m_action, 1u}, err)
                           .Code() == ErrorCode::InvalidHandle,
                   "reject invalid context handle");
        }
        {
            // Corrupt default representations for Int32 and Bool fields.
            const char* badIntDefaults[] = {"", "-2147483649", "12abc", "nan"};
            for (size_t i = 0u; i < sizeof(badIntDefaults) / sizeof(badIntDefaults[0]); ++i) {
                ui::UiProperty props[5]{};
                for (size_t p = 0u; p < 5u; ++p) props[p] = m_properties[p];
                for (ui::UiProperty& p : props) {
                    if (p.id == Fields::kGold) p.defaultRepr = badIntDefaults[i];
                }
                ui::UiBindingError err{};
                expect(system.LoadBoundDocument(ctx, rml, source, kSchemaSha, actualSha, {props, 5u}, {m_right, 4u},
                                                {&m_action, 1u}, err)
                               .Code() == ErrorCode::IncompatibleContent,
                       "reject corrupt Int32 default representation");
            }
            ui::UiProperty propsBool[5]{};
            for (size_t p = 0u; p < 5u; ++p) propsBool[p] = m_properties[p];
            for (ui::UiProperty& p : propsBool) {
                if (p.id == Fields::kBonusActive) p.defaultRepr = "yes";
            }
            ui::UiBindingError err{};
            expect(system.LoadBoundDocument(ctx, rml, source, kSchemaSha, actualSha, {propsBool, 5u}, {m_right, 4u},
                                            {&m_action, 1u}, err)
                           .Code() == ErrorCode::IncompatibleContent,
                   "reject corrupt Bool default representation");
        }
        {
            // Invalid-value & stale-document guards on SetBound* APIs.
            expect(system.SetBoundFloat32(ui::UiDocumentHandle{}, Fields::kScore, NAN).Code() ==
                       ErrorCode::InvalidArgument,
                   "reject NaN SetBoundFloat32");
            expect(system.SetBoundText(ui::UiDocumentHandle{}, Fields::kStatusLabel, StringView("\xFF\xFE", 2u))
                           .Code() == ErrorCode::InvalidArgument,
                   "reject invalid UTF-8 SetBoundText");
            expect(system.SetBoundInt32(ui::UiDocumentHandle{99u, 99u, 99u}, Fields::kScore, 1).Code() ==
                       ErrorCode::StaleLease,
                   "reject stale document handle on SetBoundInt32");
        }

        // 2. Stale bindGeneration, tail-slot cleanup, and 0-leak checks on UiVirtualizedListController.
        {
            HeapAllocator localHeap{};
            const AllocatorContext localAlloc = localHeap.Context();
            {
                ui::UiVirtualizedListController vlist;

                // Reject invalid configs cleanly.
                ui::UiVirtualListConfig badCfg{};
                expect(vlist.Initialize(badCfg).Code() == ErrorCode::InvalidArgument, "vlist reject invalid allocator");
                badCfg.allocator = localAlloc;
                badCfg.viewportHeightPx = 0.0f;
                badCfg.itemStridePx = 30.0f;
                expect(vlist.Initialize(badCfg).Code() == ErrorCode::InvalidArgument, "vlist reject zero viewport");
                badCfg.viewportHeightPx = 120.0f;
                badCfg.itemStridePx = NAN;
                expect(vlist.Initialize(badCfg).Code() == ErrorCode::InvalidArgument, "vlist reject NaN stride");
                badCfg.itemStridePx = 30.0f;
                badCfg.overscanRows = ui::UiVirtualizedListController::kMaxOverscanRows + 1u;
                expect(vlist.Initialize(badCfg).Code() == ErrorCode::OutOfCapacity, "vlist reject overscan cap");

                ui::UiVirtualListConfig cfg{};
                cfg.allocator = localAlloc;
                cfg.viewportHeightPx = 120.0f;
                cfg.itemStridePx = 30.0f;
                cfg.overscanRows = 1u;
                cfg.maxPoolRows = 8u;
                cfg.totalItemCount = 12u;
                expect(vlist.Initialize(cfg).IsOk(), "vlist init");

                auto provider = [](void*, uint32_t idx, ui::UiVirtualListItemData& out) noexcept -> bool {
                    out.stableKey = UINT64_C(1000) + static_cast<uint64_t>(idx);
                    char buf[32]{};
                    const int n = snprintf(buf, sizeof(buf), "Row_%u", static_cast<unsigned>(idx));
                    out.primaryText.Assign(StringView(buf, n > 0 ? static_cast<size_t>(n) : 0u));
                    out.secondaryText.Assign(StringView("ok"));
                    out.badgeValue = static_cast<int32_t>(idx);
                    out.enabled = true;
                    return true;
                };

                const Result<ui::UiContextHandle> tmpCtxRes = system.CreateContext("data03_vlist_guard", 256, 256, 1.0f);
                expect(tmpCtxRes.IsOk(), "vlist create temporary context");
                if (tmpCtxRes.IsOk()) {
                    const ui::UiContextHandle tmpCtx = tmpCtxRes.Value();
                    ui::UiVirtualListModelBindingConfig bindCfg{};
                    bindCfg.uiSystem = &system;
                    bindCfg.context = tmpCtx;
                    bindCfg.modelName = StringView("vlist_guard");
                    bindCfg.itemProvider = provider;
                    expect(vlist.BindToDataModel(bindCfg).IsOk(), "vlist bind DataModel");
                    expect(vlist.BindToDataModel(bindCfg).Code() == ErrorCode::AlreadyExists,
                           "vlist reject duplicate BindToDataModel");

                    // Record initial bindGenerations for active slots 0..4 before scrolling.
                    const Span<const ui::UiVirtualListRowBinding> b0 = vlist.GetPoolBindings();
                    expect(b0.Size() == 8u && b0[0].active && b0[3].active && b0[4].active && !b0[5].active,
                           "vlist initial active window 0..4");
                    const uint64_t oldGen0 = b0[0].bindGeneration;
                    const uint64_t oldGen3 = b0[3].bindGeneration;
                    expect(oldGen0 > 0u && oldGen3 > 0u, "vlist initial bindGenerations non-zero");

                    // Scroll to offset 180px (rows 5..10 active -> slot 0 recycled to item 8, slot 3 deactivated).
                    expect(vlist.SetScrollOffset(180.0f).IsOk(), "vlist scroll to 180px");
                    const Span<const ui::UiVirtualListRowBinding> b1 = vlist.GetPoolBindings();
                    expect(b1[0].active && b1[0].itemIndex == 8u && b1[0].bindGeneration > oldGen0,
                           "vlist slot 0 recycled with bumped bindGeneration");
                    expect(!b1[3].active && b1[3].bindGeneration > oldGen3 && b1[3].itemIndex == 0u &&
                               b1[3].itemKey == 0u,
                           "vlist deactivated slot 3 reset with bumped bindGeneration");

                    ui::UiVirtualListItemData asyncItem{};
                    asyncItem.stableKey = b1[0].itemKey;
                    asyncItem.primaryText.Assign(StringView("Async8"));
                    asyncItem.secondaryText.Assign(StringView("fresh"));
                    asyncItem.badgeValue = 88;
                    const uint64_t staleBefore = vlist.GetStats().staleAsyncCommitsRejected;

                    // Reject stale bindGeneration, zero generation, out-of-range slot, inactive slot, bad key, bad UTF-8.
                    expect(!vlist.TryCommitAsyncRowData(0u, oldGen0, asyncItem, b1[0].itemKey),
                           "vlist reject stale bindGeneration on recycled slot");
                    expect(!vlist.TryCommitAsyncRowData(0u, 0u, asyncItem, b1[0].itemKey),
                           "vlist reject zero bindGeneration");
                    expect(!vlist.TryCommitAsyncRowData(8u, b1[0].bindGeneration, asyncItem),
                           "vlist reject out-of-range slot");
                    expect(!vlist.TryCommitAsyncRowData(3u, oldGen3, asyncItem),
                           "vlist reject stale bindGeneration on inactive slot");
                    expect(!vlist.TryCommitAsyncRowData(3u, b1[3].bindGeneration, asyncItem),
                           "vlist reject current bindGeneration on inactive slot");
                    expect(!vlist.TryCommitAsyncRowData(0u, b1[0].bindGeneration, asyncItem, b1[0].itemKey + 99u),
                           "vlist reject mismatched expectedItemKey");
                    ui::UiVirtualListItemData badUtf8 = asyncItem;
                    badUtf8.primaryText.Assign(StringView("\xFF\xFE", 2u));
                    expect(!vlist.TryCommitAsyncRowData(0u, b1[0].bindGeneration, badUtf8, b1[0].itemKey),
                           "vlist reject invalid UTF-8 async payload");
                    expect(vlist.GetStats().staleAsyncCommitsRejected == staleBefore + 7u,
                           "vlist counted all 7 rejected async commits");

                    // Matching slot + bindGeneration + key succeeds and syncs cleanly.
                    expect(vlist.TryCommitAsyncRowData(0u, b1[0].bindGeneration, asyncItem, b1[0].itemKey),
                           "vlist accept valid async commit");
                    const Result<uint32_t> syncRes1 = vlist.SyncDataModel();
                    expect(syncRes1.IsOk() && syncRes1.Value() > 0u, "vlist SyncDataModel after scroll + async commit");

                    // Tail-slot cleanup on NotifyItemsRemoved(3, 3) shrinking 6 -> 3 items.
                    expect(vlist.SetScrollOffset(0.0f).IsOk() && vlist.SetTotalItemCount(6u).IsOk(),
                           "vlist reset to top with 6 items");
                    const Span<const ui::UiVirtualListRowBinding> bPre = vlist.GetPoolBindings();
                    expect(bPre[3].active && bPre[4].active && !bPre[5].active, "vlist slots 3 & 4 active pre-remove");
                    const uint64_t genPre0 = bPre[0].bindGeneration;
                    const uint64_t genPre3 = bPre[3].bindGeneration;
                    const uint64_t genPre4 = bPre[4].bindGeneration;
                    ui::UiVirtualListItemData tailItem{};
                    tailItem.stableKey = bPre[4].itemKey;
                    tailItem.primaryText.Assign(StringView("Tail4"));
                    expect(vlist.TryCommitAsyncRowData(4u, genPre4, tailItem, bPre[4].itemKey),
                           "vlist stage async override on tail slot 4");

                    expect(vlist.NotifyItemsRemoved(3u, 3u).IsOk(), "vlist NotifyItemsRemoved(3, 3)");
                    const Span<const ui::UiVirtualListRowBinding> bPost = vlist.GetPoolBindings();
                    expect(bPost[0].active && bPost[0].bindGeneration == genPre0, "vlist prefix slot 0 preserved");
                    expect(!bPost[3].active && !bPost[4].active && bPost[3].itemIndex == 0u && bPost[4].itemIndex == 0u &&
                               bPost[3].itemKey == 0u && bPost[4].itemKey == 0u && bPost[3].offsetPx == 0.0f &&
                               bPost[4].offsetPx == 0.0f,
                           "vlist tail slots 3 & 4 deactivated and zeroed");
                    expect(bPost[3].bindGeneration > genPre3 && bPost[4].bindGeneration > genPre4,
                           "vlist tail slots 3 & 4 bumped bindGeneration");
                    expect(!vlist.TryCommitAsyncRowData(4u, genPre4, tailItem),
                           "vlist stale tail-slot commit rejected after remove");
                    expect(!vlist.TryCommitAsyncRowData(4u, bPost[4].bindGeneration, tailItem),
                           "vlist inactive tail-slot commit rejected");
                    expect(vlist.NotifyItemsRemoved(2u, 5u).Code() == ErrorCode::InvalidArgument,
                           "vlist reject out-of-bounds NotifyItemsRemoved");
                    expect(vlist.NotifyItemsInserted(99u, 1u).Code() == ErrorCode::InvalidArgument,
                           "vlist reject out-of-bounds NotifyItemsInserted");

                    // Shifted slots on NotifyItemsInserted(1, 2) bump bindGeneration while preserving slot 0.
                    const uint64_t genBeforeIns0 = bPost[0].bindGeneration;
                    const uint64_t genBeforeIns1 = bPost[1].bindGeneration;
                    expect(vlist.NotifyItemsInserted(1u, 2u).IsOk(), "vlist NotifyItemsInserted(1, 2)");
                    const Span<const ui::UiVirtualListRowBinding> bIns = vlist.GetPoolBindings();
                    expect(bIns[0].active && bIns[0].bindGeneration == genBeforeIns0,
                           "vlist slot 0 unaffected by insert at 1");
                    expect(bIns[1].active && bIns[1].bindGeneration > genBeforeIns1,
                           "vlist shifted slot 1 bumped bindGeneration");
                    expect(!vlist.TryCommitAsyncRowData(1u, genBeforeIns1, tailItem),
                           "vlist reject stale commit for shifted slot 1");
                    expect(vlist.SyncDataModel().IsOk(), "vlist SyncDataModel after tail-slot & insert ops");

                    vlist.UnbindDataModel();
                    expect(!vlist.IsBoundToDataModel(), "vlist unbound cleanly");
                    expect(system.DestroyContext(tmpCtx).IsOk(), "vlist destroy temporary context");
                }
                vlist.Shutdown();
            }
            expect(localHeap.ActiveCount() == 0u && localHeap.ActiveBytes() == 0u &&
                       localHeap.InvalidDeallocationCount() == 0u,
                   "vlist zero leaks on isolated allocator");
        }

        return failures == 0u;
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
