#include <new>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

#include "cooked_bundle.hpp"
#include "engine_c_api.h"
#include "nova_extension_api.h"
#include "packaging.hpp"
#include "reflection.hpp"
#include "reload.hpp"
#include "sust03_plugins.h"

using namespace nova;
using namespace nova::reload;
using namespace nova::pkg;
using namespace nova::asset::cook;

namespace {

struct TestContext {
    uint64_t cases = 0;
    uint64_t failedCases = 0;
    uint64_t checks = 0;
    uint64_t failures = 0;
    const char* currentCase = "";
    uint64_t caseChecks = 0;
    uint64_t caseFailures = 0;

    void BeginCase(const char* name) noexcept {
        currentCase = name;
        caseChecks = 0;
        caseFailures = 0;
    }

    bool Check(bool condition, const char* expr, const char* file, int line) noexcept {
        ++checks;
        ++caseChecks;
        if (!condition) {
            ++failures;
            ++caseFailures;
            printf("FAIL %s: %s (%s:%d)\n", currentCase, expr, file, line);
        }
        return condition;
    }

    void EndCase() noexcept {
        ++cases;
        if (caseFailures != 0) {
            ++failedCases;
        }
        printf("%s %s (%llu checks)\n", caseFailures == 0 ? "PASS" : "FAIL", currentCase,
               static_cast<unsigned long long>(caseChecks));
    }
};

#define SUST03_CHECK(ctx, ...) (ctx).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __FILE__, __LINE__)

class FaultInjectingAllocator final : public IAllocator {
public:
    FaultInjectingAllocator() noexcept = default;
    ~FaultInjectingAllocator() override = default;

    void ArmFailAfter(uint32_t successfulAllocsBeforeFail) noexcept {
        m_armed = true;
        m_remainingBeforeFail = successfulAllocsBeforeFail;
        m_injectedFailures = 0;
    }

    void Disarm() noexcept { m_armed = false; }

    [[nodiscard]] uint32_t InjectedFailures() const noexcept { return m_injectedFailures; }
    [[nodiscard]] uint64_t ActiveCount() const noexcept { return m_heap.ActiveCount(); }
    [[nodiscard]] uint64_t ActiveBytes() const noexcept { return m_heap.ActiveBytes(); }
    [[nodiscard]] uint64_t InvalidDeallocs() const noexcept { return m_heap.InvalidDeallocationCount(); }
    [[nodiscard]] uint64_t CrossContextDeallocs() const noexcept { return m_heap.CrossContextDeallocationCount(); }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_heap.InstanceId(); }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        if (m_armed) {
            if (m_remainingBeforeFail == 0u) {
                ++m_injectedFailures;
                return nullptr;
            }
            --m_remainingBeforeFail;
        }
        return m_heap.Allocate(sizeBytes, alignment);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        return m_heap.Deallocate(ptr, sizeBytes, alignment);
    }

private:
    HeapAllocator m_heap;
    bool m_armed = false;
    uint32_t m_remainingBeforeFail = 0;
    uint32_t m_injectedFailures = 0;
};

/* ---- Static C99 plugin table loader (Emscripten WASM) ---- */
enum class PluginRole : uint8_t {
    V1 = 0,
    V2,
    BadMajor,
    ShortStruct,
    PartialFail,
    Rec06Ok,
};

struct LoadedPlugin {
    NovaExtensionEntryFn entry = nullptr;
    bool loaded = false;

    bool Load(const char* pluginDir, PluginRole role) noexcept {
        if (loaded) {
            return false;
        }
        (void)pluginDir;
        switch (role) {
            case PluginRole::V1: entry = &nova_sust03_v1_entry; break;
            case PluginRole::V2: entry = &nova_sust03_v2_entry; break;
            case PluginRole::BadMajor: entry = &nova_sust03_bad_major_entry; break;
            case PluginRole::ShortStruct: entry = &nova_sust03_short_struct_entry; break;
            case PluginRole::PartialFail: entry = &nova_sust03_partial_fail_entry; break;
            case PluginRole::Rec06Ok: entry = &nova_sust03_rec06_ok_entry; break;
        }
        loaded = (entry != nullptr);
        return loaded;
    }

    bool Unload() noexcept {
        if (!loaded) {
            return false;
        }
        entry = nullptr;
        loaded = false;
        return true;
    }
};

NovaValue MakeIntValue(int64_t v) noexcept {
    NovaValue out{};
    out.kind = NOVA_VALUE_KIND_INT64;
    out.int_value = v;
    return out;
}

NovaValue MakeStringValue(const char* text) noexcept {
    NovaValue out{};
    out.kind = NOVA_VALUE_KIND_STRING;
    out.string_data = text;
    out.string_length = static_cast<uint32_t>(strlen(text));
    return out;
}

uint32_t CStrLen(const char* text) noexcept { return static_cast<uint32_t>(strlen(text)); }

bool ContainsText(const char* haystack, const char* needle) noexcept {
    return haystack != nullptr && needle != nullptr && strstr(haystack, needle) != nullptr;
}

/* C21 observes borrowed hosts only between entry and the release callback.
 * The two C99 modules have independent runtime and user_data storage. */
struct StaticImageAudit {
    NovaExtensionHost* host;
    uint32_t entries;
    uint32_t releases;
    bool clean;
};

StaticImageAudit v1Image;
StaticImageAudit v2Image;

extern "C" int32_t EnterV1(const NovaExtensionInitInfo* info) {
    ++v1Image.entries;
    v1Image.host = static_cast<NovaExtensionToken*>(info->library_token)->host;
    return nova_sust03_v1_entry(info);
}

extern "C" int32_t EnterV2(const NovaExtensionInitInfo* info) {
    ++v2Image.entries;
    v2Image.host = static_cast<NovaExtensionToken*>(info->library_token)->host;
    return nova_sust03_v2_entry(info);
}

extern "C" int32_t ReleaseStaticImage(void* handle) {
    auto& image = *static_cast<StaticImageAudit*>(handle);
    const NovaExtensionHost* host = image.host;
    ++image.releases;
    image.clean = host != nullptr && host->magic == NOVA_EXT_HOST_MAGIC && host->registered_count == 0u &&
                  host->active_token == nullptr && host->active_alloc_count == 0u && host->active_alloc_bytes == 0u;
    image.host = nullptr;
    return NOVA_EXT_OK;
}

void CheckScoreStep(TestContext& ctx, const NovaExtensionLease& lease, int64_t expected) noexcept {
    const NovaValue delta = MakeIntValue(10);
    NovaValue result{};
    SUST03_CHECK(ctx, lease.table->call(lease.instance, lease.table->user_data, "add_score", 9u, &delta, 1u,
                                        &result) == NOVA_EXT_OK && result.int_value == expected);
}

void CheckLiveReplacement(TestContext& ctx, bool rejectLast) noexcept {
    const NovaExtensionIdentity hostIdentity = NOVA_EXTENSION_GENERATED_IDENTITY;
    NovaExtensionSlot slot{};
    v1Image = {};
    v2Image = {};
    nova_sust03_v1_audit = {};
    nova_sust03_v2_audit = {};
    NovaExtensionImage oldImage{EnterV1, nova_sust03_v1_identity, &v1Image, ReleaseStaticImage};
    NovaExtensionImage nextImage{EnterV2, nova_sust03_v2_identity, &v2Image, ReleaseStaticImage};
    const NovaExtensionState fresh{NOVA_SUST03_DYN_LANG_NAME, CStrLen(NOVA_SUST03_DYN_LANG_NAME), nullptr, 0u};
    SUST03_CHECK(ctx, NovaExtension_Prepare(&slot, &hostIdentity, &oldImage, &fresh, 1u, 0u) == NOVA_EXT_OK);
    SUST03_CHECK(ctx, NovaExtension_Stop(&slot) == NOVA_EXT_OK && NovaExtension_Drain(&slot) == NOVA_EXT_OK);
    SUST03_CHECK(ctx, NovaExtension_Publish(&slot, 0u) == NOVA_EXT_OK && oldImage.library == nullptr);
    NovaExtensionLease old{};
    if (!SUST03_CHECK(ctx, NovaExtension_Acquire(&slot, 0u, &old) == NOVA_EXT_OK)) {
        return;
    }
    CheckScoreStep(ctx, old, 10);
    uint8_t bytes[128]{};
    uint32_t written = 0u;
    SUST03_CHECK(ctx, old.table->snapshot(old.instance, old.table->user_data, bytes, sizeof(bytes), &written) ==
                          NOVA_EXT_OK && written > 1u);
    const auto* original = slot.active;
    const uint64_t revision = slot.revision;
    const auto* host = old.token->host;
    const uint32_t balance = host->active_alloc_bytes;
    SUST03_CHECK(ctx, host == v1Image.host && host->active_alloc_count == 1u && balance != 0u &&
                          host->allocations[0].owner_domain == 101u);
    NovaExtensionState states[] = {{fresh.language, fresh.language_length, bytes, written},
                                   {fresh.language, fresh.language_length, bytes, written}};
    if (rejectLast) {
        SUST03_CHECK(ctx, NovaExtension_Return(&old) == NOVA_EXT_OK);
        const char* const fields[] = {"NOVA_GEN_API_MAJOR", "NOVA_GEN_API_MINOR", "NOVA_GEN_SCHEMA_VERSION",
                                      "NOVA_GEN_API_SCHEMA_SHA256"};
        for (uint32_t field = 0; field < 4u; ++field) {
            NovaExtensionImage incompatible = nextImage;
            switch (field) {
                case 0: ++incompatible.identity.major; break;
                case 1: ++incompatible.identity.minor; break;
                case 2: ++incompatible.identity.schema_version; break;
                case 3: incompatible.identity.sha256[63] = nextImage.identity.sha256[63] == '0' ? '1' : '0'; break;
            }
            SUST03_CHECK(ctx, NovaExtension_Prepare(&slot, &hostIdentity, &incompatible, states, 2u, 1u) ==
                                  NOVA_EXT_ERR_ABI_MISMATCH);
            SUST03_CHECK(ctx, ContainsText(slot.diagnostic, fields[field]));
            SUST03_CHECK(ctx, v2Image.entries == 0u && incompatible.library == &v2Image &&
                                  slot.active == original && slot.candidate == nullptr);
        }
        --states[1].size;
        SUST03_CHECK(ctx, NovaExtension_Prepare(&slot, &hostIdentity, &nextImage, states, 2u, 1u) ==
                              NOVA_EXT_ERR_INVALID_ARGUMENT);
        SUST03_CHECK(ctx, v2Image.entries == 1u && v2Image.releases == 1u && v2Image.clean &&
                              nextImage.library == nullptr && nova_sust03_v2_audit.created == 2u &&
                              nova_sust03_v2_audit.restored == 1u && nova_sust03_v2_audit.freed == 2u);
        SUST03_CHECK(ctx, slot.active == original && slot.revision == revision && slot.candidate == nullptr &&
                              slot.retired == nullptr && v1Image.releases == 0u);
        if (!SUST03_CHECK(ctx, NovaExtension_Acquire(&slot, 0u, &old) == NOVA_EXT_OK)) {
            return;
        }
        CheckScoreStep(ctx, old, 20);
        SUST03_CHECK(ctx, host == old.token->host && host->active_token == old.token &&
                              host->allocations[0].owner_domain == 101u && host->allocations[0].user_ptr == old.instance &&
                              host->active_alloc_count == 1u && host->active_alloc_bytes == balance);
        SUST03_CHECK(ctx, NovaExtension_Return(&old) == NOVA_EXT_OK);
    } else {
        NovaExtensionPin pin{};
        SUST03_CHECK(ctx, NovaExtension_Pin(old.token, &pin) == NOVA_EXT_OK);
        SUST03_CHECK(ctx, NovaExtension_Prepare(&slot, &hostIdentity, &nextImage, states, 2u, 1u) == NOVA_EXT_OK);
        SUST03_CHECK(ctx, v2Image.host != nullptr && v2Image.host != host && v2Image.host->active_token != old.token &&
                              v2Image.host->active_alloc_count == 2u && nova_sust03_v2_audit.restored == 2u);
        SUST03_CHECK(ctx, balance == 64u && v2Image.host && v2Image.host->active_alloc_bytes == 144u &&
                              v2Image.host->allocations[0].owner_domain == 102u &&
                              v2Image.host->allocations[1].owner_domain == 102u);
        SUST03_CHECK(ctx, NovaExtension_Stop(&slot) == NOVA_EXT_OK);
        NovaExtensionLease next{};
        SUST03_CHECK(ctx, NovaExtension_Acquire(&slot, 0u, &next) == NOVA_EXT_ERR_INVALID_STATE);
        SUST03_CHECK(ctx, NovaExtension_Drain(&slot) == NOVA_EXT_ERR_INVALID_STATE);
        SUST03_CHECK(ctx, NovaExtension_Publish(&slot, 1u) == NOVA_EXT_ERR_INVALID_STATE && slot.active == original);
        SUST03_CHECK(ctx, NovaExtension_Return(&old) == NOVA_EXT_OK && NovaExtension_Drain(&slot) == NOVA_EXT_OK);
        SUST03_CHECK(ctx, NovaExtension_Publish(&slot, 1u) == NOVA_EXT_OK && slot.active != original &&
                              slot.revision == revision + 1u);
        SUST03_CHECK(ctx, NovaExtension_Cleanup(&slot) == NOVA_EXT_ERR_INVALID_STATE && slot.retired == original);
        SUST03_CHECK(ctx, nova_sust03_v1_audit.freed == 1u && v1Image.releases == 0u);
        NovaValue probe{};
        SUST03_CHECK(ctx, nova_value_release_v1(pin.token, &probe) == NOVA_EXT_ERR_INVALID_TOKEN);
        SUST03_CHECK(ctx, NovaExtension_Publish(&slot, 1u) == NOVA_EXT_ERR_INVALID_STATE &&
                              slot.revision == revision + 1u);
        SUST03_CHECK(ctx, NovaExtension_Unpin(&pin) == NOVA_EXT_OK && NovaExtension_Cleanup(&slot) == NOVA_EXT_OK);
        if (!SUST03_CHECK(ctx, NovaExtension_Acquire(&slot, 1u, &next) == NOVA_EXT_OK)) {
            return;
        }
        CheckScoreStep(ctx, next, 30);
        const uint32_t newBalance = next.token->host->active_alloc_bytes;
        SUST03_CHECK(ctx, nova_free_v1(next.token, 101u, next.instance) == NOVA_EXT_ERR_CROSS_DOMAIN);
        SUST03_CHECK(ctx, newBalance > 0u && next.token->host->active_alloc_bytes == newBalance &&
                              next.token->host->active_alloc_count == 2u);
        SUST03_CHECK(ctx, NovaExtension_Return(&next) == NOVA_EXT_OK);
    }
    SUST03_CHECK(ctx, NovaExtension_Unload(&slot) == NOVA_EXT_OK && slot.active == nullptr && slot.retired == nullptr);
    SUST03_CHECK(ctx, v1Image.clean && v1Image.releases == 1u && nova_sust03_v1_audit.freed == 1u);
    SUST03_CHECK(ctx, v2Image.clean && v2Image.releases == 1u && nova_sust03_v2_audit.freed == 2u);
}

/* ========================================================================= */
/* CASE 1: Dynamic Plugin Load -> Execute -> Unload -> Reload v2 (0 leaks)   */
/* ========================================================================= */
void Case01DynamicPluginLifecycleAndReload(TestContext& ctx, const char* pluginDir) noexcept {
    NovaExtensionHost host;
    NovaExtensionHost_Init(&host);
    uint8_t v1Snapshot[128]{};
    uint32_t v1SnapshotBytes = 0u;

    /* Phase 1: Load v1 plugin, run gameplay logic, capture snapshot, unregister & unload */
    {
        LoadedPlugin pluginV1;
        SUST03_CHECK(ctx, pluginV1.Load(pluginDir, PluginRole::V1));
        NovaExtensionToken tokenV1;
        SUST03_CHECK(ctx, NovaExtensionHost_IssueToken(&host, &tokenV1) == &tokenV1);
        NovaExtensionInitInfo infoV1;
        NovaExtensionHost_FillInitInfo(&host, &tokenV1, &infoV1);
        SUST03_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host, &infoV1, pluginV1.entry) == NOVA_EXT_OK);
        SUST03_CHECK(ctx, host.registered_count == 1u);
        SUST03_CHECK(ctx, NovaExtensionHost_TraceCount(&host) == 1u);

        const NovaLanguageTableV1* tbl =
            NovaExtensionHost_FindLanguage(&host, NOVA_SUST03_DYN_LANG_NAME, CStrLen(NOVA_SUST03_DYN_LANG_NAME));
        SUST03_CHECK(ctx, tbl != nullptr);
        if (tbl != nullptr) {
            void* inst = tbl->create(tbl->user_data);
            SUST03_CHECK(ctx, inst != nullptr);
            SUST03_CHECK(ctx, NovaExtensionHost_ActiveAllocCount(&host) == 1u);
            if (inst != nullptr) {
                NovaValue out{};
                SUST03_CHECK(ctx, tbl->call(inst, tbl->user_data, "get_version", 11u, nullptr, 0u, &out) ==
                                      NOVA_EXT_OK &&
                                      out.int_value == 1);
                NovaValue delta = MakeIntValue(10);
                SUST03_CHECK(ctx, tbl->call(inst, tbl->user_data, "add_score", 9u, &delta, 1u, &out) == NOVA_EXT_OK &&
                                      out.int_value == 10);
                NovaValue heroName = MakeStringValue("alpha");
                SUST03_CHECK(ctx, tbl->set(inst, tbl->user_data, "name", 4u, &heroName) == NOVA_EXT_OK);
                SUST03_CHECK(ctx, tbl->snapshot(inst, tbl->user_data, v1Snapshot, sizeof(v1Snapshot),
                                                &v1SnapshotBytes) == NOVA_EXT_OK &&
                                      v1SnapshotBytes == 33u);
                tbl->destroy(inst, tbl->user_data);
            }
        }
        SUST03_CHECK(ctx, NovaExtensionHost_ActiveAllocCount(&host) == 0u &&
                              NovaExtensionHost_ActiveAllocBytes(&host) == 0u);
        SUST03_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(&host, NOVA_SUST03_DYN_LANG_NAME,
                                                               CStrLen(NOVA_SUST03_DYN_LANG_NAME)) == NOVA_EXT_OK);
        SUST03_CHECK(ctx, host.registered_count == 0u);
        SUST03_CHECK(ctx, NovaExtensionHost_FindLanguage(&host, NOVA_SUST03_DYN_LANG_NAME,
                                                         CStrLen(NOVA_SUST03_DYN_LANG_NAME)) == nullptr);
        NovaExtensionHost_RevokeToken(&host, &tokenV1);
        /* Revoked token must be rejected after unload */
        SUST03_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host, &infoV1, pluginV1.entry) == NOVA_EXT_ERR_INVALID_TOKEN);
        SUST03_CHECK(ctx, pluginV1.Unload());
    }

    /* Phase 2: Reload compatible v2 plugin, migrate v1 snapshot -> v2, execute upgraded v2 rule */
    {
        LoadedPlugin pluginV2;
        SUST03_CHECK(ctx, pluginV2.Load(pluginDir, PluginRole::V2));
        NovaExtensionToken tokenV2;
        SUST03_CHECK(ctx, NovaExtensionHost_IssueToken(&host, &tokenV2) == &tokenV2);
        NovaExtensionInitInfo infoV2;
        NovaExtensionHost_FillInitInfo(&host, &tokenV2, &infoV2);
        SUST03_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host, &infoV2, pluginV2.entry) == NOVA_EXT_OK);
        SUST03_CHECK(ctx, host.registered_count == 1u);
        SUST03_CHECK(ctx, NovaExtensionHost_TraceCount(&host) == 2u);

        const NovaLanguageTableV1* tbl =
            NovaExtensionHost_FindLanguage(&host, NOVA_SUST03_DYN_LANG_NAME, CStrLen(NOVA_SUST03_DYN_LANG_NAME));
        SUST03_CHECK(ctx, tbl != nullptr);
        if (tbl != nullptr) {
            void* inst = tbl->create(tbl->user_data);
            SUST03_CHECK(ctx, inst != nullptr && NovaExtensionHost_ActiveAllocCount(&host) == 1u);
            if (inst != nullptr) {
                NovaValue out{};
                SUST03_CHECK(ctx, tbl->call(inst, tbl->user_data, "get_version", 11u, nullptr, 0u, &out) ==
                                      NOVA_EXT_OK &&
                                      out.int_value == 2);
                /* Restore v1 binary snapshot into v2 instance */
                SUST03_CHECK(ctx, tbl->restore(inst, tbl->user_data, v1Snapshot, v1SnapshotBytes) == NOVA_EXT_OK);
                SUST03_CHECK(ctx, tbl->get(inst, tbl->user_data, "score", 5u, &out) == NOVA_EXT_OK &&
                                      out.int_value == 10);
                SUST03_CHECK(ctx, tbl->get(inst, tbl->user_data, "bonus", 5u, &out) == NOVA_EXT_OK &&
                                      out.int_value == 5);
                SUST03_CHECK(ctx, tbl->get(inst, tbl->user_data, "name", 4u, &out) == NOVA_EXT_OK &&
                                      out.kind == NOVA_VALUE_KIND_STRING && out.string_length == 5u &&
                                      memcmp(out.string_data, "alpha", 5u) == 0);
                /* v2 add_score doubles delta: 10 + 2*10 = 30, then v2_bonus adds 5 -> 35 */
                NovaValue delta = MakeIntValue(10);
                SUST03_CHECK(ctx, tbl->call(inst, tbl->user_data, "add_score", 9u, &delta, 1u, &out) == NOVA_EXT_OK &&
                                      out.int_value == 30);
                SUST03_CHECK(ctx, tbl->call(inst, tbl->user_data, "v2_bonus", 8u, nullptr, 0u, &out) == NOVA_EXT_OK &&
                                      out.int_value == 35);
                /* Reject unsupported snapshot version 3 */
                uint8_t badSnap[36]{};
                memcpy(badSnap, v1Snapshot, 28u);
                badSnap[4] = 3u;
                SUST03_CHECK(ctx, tbl->restore(inst, tbl->user_data, badSnap, 36u) == NOVA_EXT_ERR_INVALID_STATE);
                SUST03_CHECK(ctx, tbl->get(inst, tbl->user_data, "score", 5u, &out) == NOVA_EXT_OK &&
                                      out.int_value == 35);
                tbl->destroy(inst, tbl->user_data);
            }
        }
        SUST03_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(&host, NOVA_SUST03_DYN_LANG_NAME,
                                                               CStrLen(NOVA_SUST03_DYN_LANG_NAME)) == NOVA_EXT_OK);
        NovaExtensionHost_RevokeToken(&host, &tokenV2);
        SUST03_CHECK(ctx, pluginV2.Unload());
    }

    /* Phase 3: 5x repeated unload/reload churn loop verifying 0 leaks and clean re-init */
    for (uint32_t cycle = 0; cycle < 5u; ++cycle) {
        const PluginRole role = (cycle % 2u == 0u) ? PluginRole::V1 : PluginRole::V2;
        const int64_t expectedVersion = (cycle % 2u == 0u) ? 1 : 2;
        LoadedPlugin plug;
        SUST03_CHECK(ctx, plug.Load(pluginDir, role));
        NovaExtensionToken tok;
        SUST03_CHECK(ctx, NovaExtensionHost_IssueToken(&host, &tok) == &tok);
        NovaExtensionInitInfo info;
        NovaExtensionHost_FillInitInfo(&host, &tok, &info);
        SUST03_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host, &info, plug.entry) == NOVA_EXT_OK);
        const NovaLanguageTableV1* tbl =
            NovaExtensionHost_FindLanguage(&host, NOVA_SUST03_DYN_LANG_NAME, CStrLen(NOVA_SUST03_DYN_LANG_NAME));
        SUST03_CHECK(ctx, tbl != nullptr);
        if (tbl != nullptr) {
            void* inst = tbl->create(tbl->user_data);
            SUST03_CHECK(ctx, inst != nullptr);
            if (inst != nullptr) {
                NovaValue ver{};
                SUST03_CHECK(ctx, tbl->call(inst, tbl->user_data, "get_version", 11u, nullptr, 0u, &ver) ==
                                      NOVA_EXT_OK &&
                                      ver.int_value == expectedVersion);
                tbl->destroy(inst, tbl->user_data);
            }
        }
        SUST03_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(&host, NOVA_SUST03_DYN_LANG_NAME,
                                                               CStrLen(NOVA_SUST03_DYN_LANG_NAME)) == NOVA_EXT_OK);
        NovaExtensionHost_RevokeToken(&host, &tok);
        SUST03_CHECK(ctx, plug.Unload());
        SUST03_CHECK(ctx, host.registered_count == 0u && NovaExtensionHost_ActiveAllocCount(&host) == 0u &&
                              NovaExtensionHost_ActiveAllocBytes(&host) == 0u);
    }

    printf("SUST03_CASE01 v1_score=10 v2_migrated_score=35 reload_cycles=5 leaks=%u\n",
           static_cast<unsigned>(NovaExtensionHost_ActiveAllocCount(&host)));
}

/* ========================================================================= */
/* CASE 2: ABI Rejection (Bad Major, Short Struct) & REC-06 Partial Failure  */
/* ========================================================================= */
void Case02AbiRejectionAndRec06Recovery(TestContext& ctx, const char* pluginDir) noexcept {
    NovaExtensionHost host;
    NovaExtensionHost_Init(&host);
    NovaExtensionToken token;
    SUST03_CHECK(ctx, NovaExtensionHost_IssueToken(&host, &token) == &token);
    NovaExtensionInitInfo info;
    NovaExtensionHost_FillInitInfo(&host, &token, &info);

    /* Load baseline v1 plugin so we confirm rejected plugins NEVER pollute an active plugin */
    LoadedPlugin pluginV1;
    SUST03_CHECK(ctx, pluginV1.Load(pluginDir, PluginRole::V1));
    SUST03_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host, &info, pluginV1.entry) == NOVA_EXT_OK);
    const NovaLanguageTableV1* baselineTbl =
        NovaExtensionHost_FindLanguage(&host, NOVA_SUST03_DYN_LANG_NAME, CStrLen(NOVA_SUST03_DYN_LANG_NAME));
    SUST03_CHECK(ctx, baselineTbl != nullptr && host.registered_count == 1u);

    /* 2A: Incompatible abi_major plugin rejected cleanly */
    {
        LoadedPlugin badMajor;
        SUST03_CHECK(ctx, badMajor.Load(pluginDir, PluginRole::BadMajor));
        SUST03_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host, &info, badMajor.entry) == NOVA_EXT_ERR_ABI_MISMATCH);
        SUST03_CHECK(ctx, host.registered_count == 1u);
        SUST03_CHECK(ctx, NovaExtensionHost_FindLanguage(&host, "sust03-bad-major", 16u) == nullptr);
        SUST03_CHECK(ctx, badMajor.Unload());
    }

    /* 2B: Short struct plugin rejected cleanly (0 OOB under ASan) */
    {
        LoadedPlugin shortStruct;
        SUST03_CHECK(ctx, shortStruct.Load(pluginDir, PluginRole::ShortStruct));
        SUST03_CHECK(ctx,
                     NovaExtensionHost_InvokeEntry(&host, &info, shortStruct.entry) == NOVA_EXT_ERR_SHORT_STRUCT);
        SUST03_CHECK(ctx, host.registered_count == 1u);
        SUST03_CHECK(ctx, shortStruct.Unload());
    }

    /* 2C: Host-side init_info major mismatch and exact heap short-prefix rejection */
    {
        NovaExtensionInitInfo badHostMajor = info;
        badHostMajor.abi_major = 2u;
        SUST03_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host, &badHostMajor, pluginV1.entry) ==
                              NOVA_EXT_ERR_ABI_MISMATCH);

        size_t shortInitSize = NOVA_EXT_INIT_INFO_REQUIRED_SIZE - 4u;
        void* shortBuf = malloc(shortInitSize);
        SUST03_CHECK(ctx, shortBuf != nullptr);
        if (shortBuf != nullptr) {
            uint32_t sz = static_cast<uint32_t>(shortInitSize);
            memcpy(shortBuf, &info, shortInitSize);
            memcpy(shortBuf, &sz, sizeof(sz));
            SUST03_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host, static_cast<NovaExtensionInitInfo*>(shortBuf),
                                                            pluginV1.entry) == NOVA_EXT_ERR_SHORT_STRUCT);
            free(shortBuf);
        }
        /* Exact required prefix size (without optional trailing fields) MUST succeed on fresh host */
        NovaExtensionHost prefixHost;
        NovaExtensionHost_Init(&prefixHost);
        NovaExtensionToken prefixTok;
        SUST03_CHECK(ctx, NovaExtensionHost_IssueToken(&prefixHost, &prefixTok) == &prefixTok);
        NovaExtensionInitInfo fullPrefix;
        NovaExtensionHost_FillInitInfo(&prefixHost, &prefixTok, &fullPrefix);
        void* exactPrefixBuf = malloc(NOVA_EXT_INIT_INFO_REQUIRED_SIZE);
        SUST03_CHECK(ctx, exactPrefixBuf != nullptr);
        if (exactPrefixBuf != nullptr) {
            uint32_t req = static_cast<uint32_t>(NOVA_EXT_INIT_INFO_REQUIRED_SIZE);
            memcpy(exactPrefixBuf, &fullPrefix, NOVA_EXT_INIT_INFO_REQUIRED_SIZE);
            memcpy(exactPrefixBuf, &req, sizeof(req));
            SUST03_CHECK(ctx, NovaExtensionHost_InvokeEntry(&prefixHost,
                                                            static_cast<NovaExtensionInitInfo*>(exactPrefixBuf),
                                                            pluginV1.entry) == NOVA_EXT_OK);
            free(exactPrefixBuf);
        }
        SUST03_CHECK(ctx, prefixHost.registered_count == 1u);
        SUST03_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(&prefixHost, NOVA_SUST03_DYN_LANG_NAME,
                                                               CStrLen(NOVA_SUST03_DYN_LANG_NAME)) == NOVA_EXT_OK);
        /* Re-register pluginV1's static runtime pointer back onto primary host's token (for clean teardown) */
        SUST03_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(&host, NOVA_SUST03_DYN_LANG_NAME,
                                                               CStrLen(NOVA_SUST03_DYN_LANG_NAME)) == NOVA_EXT_OK);
        SUST03_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host, &info, pluginV1.entry) == NOVA_EXT_OK);
    }

    /* 2D: REC-06 mid-init partial registration failure -> rollback + same-name re-registration */
    {
        LoadedPlugin partialFail;
        SUST03_CHECK(ctx, partialFail.Load(pluginDir, PluginRole::PartialFail));
        SUST03_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host, &info, partialFail.entry) ==
                              NOVA_EXT_ERR_INVALID_ARGUMENT);
        /* Partial registration "sust03-rec06-a" AND orphan 192-byte host alloc MUST be rolled back! */
        SUST03_CHECK(ctx, host.registered_count == 1u);
        SUST03_CHECK(ctx, NovaExtensionHost_FindLanguage(&host, NOVA_SUST03_REC06_LANG_NAME,
                                                         CStrLen(NOVA_SUST03_REC06_LANG_NAME)) == nullptr);
        SUST03_CHECK(ctx, NovaExtensionHost_FindLanguage(&host, "sust03-rec06-b", 14u) == nullptr);
        SUST03_CHECK(ctx, NovaExtensionHost_ActiveAllocCount(&host) == 0u &&
                              NovaExtensionHost_ActiveAllocBytes(&host) == 0u);
        SUST03_CHECK(ctx, ContainsText(NovaExtensionHost_Diagnostic(&host), "REC-06"));
        SUST03_CHECK(ctx, partialFail.Unload());

        /* Recovery: immediately register valid plugin with the EXACT SAME NAME "sust03-rec06-a" */
        LoadedPlugin rec06Ok;
        SUST03_CHECK(ctx, rec06Ok.Load(pluginDir, PluginRole::Rec06Ok));
        SUST03_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host, &info, rec06Ok.entry) == NOVA_EXT_OK);
        SUST03_CHECK(ctx, host.registered_count == 2u);
        const NovaLanguageTableV1* recTbl =
            NovaExtensionHost_FindLanguage(&host, NOVA_SUST03_REC06_LANG_NAME, CStrLen(NOVA_SUST03_REC06_LANG_NAME));
        SUST03_CHECK(ctx, recTbl != nullptr);
        if (recTbl != nullptr) {
            void* inst = recTbl->create(recTbl->user_data);
            SUST03_CHECK(ctx, inst != nullptr && NovaExtensionHost_ActiveAllocCount(&host) == 1u);
            if (inst != nullptr) {
                NovaValue delta = MakeIntValue(3);
                NovaValue out{};
                SUST03_CHECK(ctx, recTbl->call(inst, recTbl->user_data, "add_score", 9u, &delta, 1u, &out) ==
                                      NOVA_EXT_OK &&
                                      out.int_value == 10);
                recTbl->destroy(inst, recTbl->user_data);
            }
        }
        SUST03_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(&host, NOVA_SUST03_REC06_LANG_NAME,
                                                               CStrLen(NOVA_SUST03_REC06_LANG_NAME)) == NOVA_EXT_OK);
        SUST03_CHECK(ctx, NovaExtensionHost_FindLanguage(&host, NOVA_SUST03_REC06_LANG_NAME,
                                                         CStrLen(NOVA_SUST03_REC06_LANG_NAME)) == nullptr);
        SUST03_CHECK(ctx, rec06Ok.Unload());
    }

    /* Verify baseline v1 plugin remained healthy throughout every rejection & REC-06 recovery */
    const NovaLanguageTableV1* stillAlive =
        NovaExtensionHost_FindLanguage(&host, NOVA_SUST03_DYN_LANG_NAME, CStrLen(NOVA_SUST03_DYN_LANG_NAME));
    SUST03_CHECK(ctx, stillAlive != nullptr && host.registered_count == 1u);
    if (stillAlive != nullptr) {
        void* inst = stillAlive->create(stillAlive->user_data);
        SUST03_CHECK(ctx, inst != nullptr);
        if (inst != nullptr) {
            NovaValue d = MakeIntValue(7);
            NovaValue r{};
            SUST03_CHECK(ctx, stillAlive->call(inst, stillAlive->user_data, "add_score", 9u, &d, 1u, &r) ==
                                  NOVA_EXT_OK &&
                                  r.int_value == 7);
            stillAlive->destroy(inst, stillAlive->user_data);
        }
    }
    SUST03_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(&host, NOVA_SUST03_DYN_LANG_NAME,
                                                           CStrLen(NOVA_SUST03_DYN_LANG_NAME)) == NOVA_EXT_OK);
    NovaExtensionHost_RevokeToken(&host, &token);
    SUST03_CHECK(ctx, pluginV1.Unload());
    SUST03_CHECK(ctx, host.registered_count == 0u && NovaExtensionHost_ActiveAllocCount(&host) == 0u &&
                          NovaExtensionHost_ActiveAllocBytes(&host) == 0u);

    printf("SUST03_CASE02 bad_major=REJECTED short_struct=REJECTED rec06_rollback=1 rec06_reregister=1 leaks=%u\n",
           static_cast<unsigned>(NovaExtensionHost_ActiveAllocCount(&host)));
}

/* ========================================================================= */
/* CASE 3: Compatibility Matrix (Reflection Schema, Script Profiles, Assets) */
/* ========================================================================= */
namespace compat_vectors {

inline constexpr uint64_t kSchemaHashOk = UINT64_C(0x5355535430330001);
inline constexpr uint64_t kSchemaHashBad = UINT64_C(0xDEADBEEF00000002);
inline constexpr uint64_t kFeatureHashOk = UINT64_C(0x53555354303300FF);

inline constexpr uint8_t kSust03PubKey[32] = {
    0xd7u, 0x5au, 0x98u, 0x01u, 0x82u, 0xb1u, 0x0au, 0xb7u, 0xd5u, 0x4bu, 0xfeu, 0xd3u, 0xc9u, 0x64u, 0x07u, 0x3au,
    0x0eu, 0xe1u, 0x72u, 0xf3u, 0xdau, 0xa6u, 0x23u, 0x25u, 0xafu, 0x02u, 0x1au, 0x68u, 0xf7u, 0x07u, 0x51u, 0x1au,
};
inline constexpr uint8_t kSust03ShellDigest[32] = {
    0x77u, 0x44u, 0x3cu, 0x6bu, 0x7au, 0x80u, 0xf8u, 0x87u, 0xbeu, 0x8bu, 0x33u, 0x04u, 0x9au, 0x9cu, 0xe2u, 0x9bu,
    0xf0u, 0x8eu, 0xd4u, 0xf2u, 0x46u, 0x36u, 0xf7u, 0x15u, 0xf9u, 0x44u, 0x96u, 0x42u, 0xd6u, 0x35u, 0xd5u, 0xcdu,
};
inline constexpr uint8_t kSust03LogicDigest[32] = {
    0x2bu, 0x4cu, 0xc9u, 0x47u, 0x0bu, 0x28u, 0x10u, 0x98u, 0xd7u, 0x01u, 0x5au, 0x1cu, 0x4eu, 0x78u, 0x3du, 0x04u,
    0xbfu, 0x8cu, 0xaeu, 0x64u, 0x40u, 0xe9u, 0x46u, 0x08u, 0xdbu, 0x62u, 0x53u, 0xe7u, 0xbdu, 0x32u, 0xb1u, 0x0bu,
};
inline constexpr uint8_t kSust03DerivedDigest[32] = {
    0x5fu, 0x59u, 0x2du, 0x11u, 0x63u, 0xd1u, 0x83u, 0x48u, 0x21u, 0xbau, 0xb3u, 0x7eu, 0x0au, 0x9du, 0xc2u, 0x5eu,
    0x79u, 0xe1u, 0x36u, 0xe4u, 0x61u, 0x46u, 0x01u, 0x39u, 0x6du, 0x9bu, 0x4eu, 0x43u, 0x86u, 0xb0u, 0x3eu, 0xc7u,
};
inline constexpr uint8_t kSigAotDataWeb[64] = {
    0x58u, 0x94u, 0xf1u, 0x9fu, 0xf3u, 0xedu, 0x6fu, 0xe7u, 0x39u, 0xa3u, 0x8bu, 0x9au, 0x64u, 0x61u, 0xf7u, 0xedu,
    0xbbu, 0x52u, 0x83u, 0x87u, 0x0fu, 0x42u, 0xe3u, 0x8eu, 0xb7u, 0x47u, 0x50u, 0xc2u, 0x29u, 0x59u, 0xc4u, 0x9au,
    0xc2u, 0x45u, 0x9au, 0xe7u, 0xbdu, 0x18u, 0xafu, 0xdcu, 0x34u, 0x7cu, 0xeau, 0x8du, 0x89u, 0x9bu, 0x98u, 0xacu,
    0xdcu, 0x5bu, 0xaeu, 0xe7u, 0xb4u, 0x4fu, 0xf2u, 0x2du, 0x07u, 0x43u, 0x7fu, 0xf6u, 0x11u, 0x95u, 0xe5u, 0x0au,
};
inline constexpr uint8_t kSigInterpSrcWeb[64] = {
    0x5au, 0xfbu, 0x1du, 0x1au, 0x53u, 0x12u, 0x0du, 0xbdu, 0x0bu, 0x04u, 0x43u, 0x54u, 0xb9u, 0xa1u, 0x31u, 0xafu,
    0x46u, 0x34u, 0xa9u, 0x88u, 0xc0u, 0x26u, 0x21u, 0x84u, 0xfbu, 0x4cu, 0x4du, 0xc3u, 0x45u, 0x56u, 0x9cu, 0x93u,
    0x83u, 0x1bu, 0xfbu, 0xacu, 0x51u, 0xc0u, 0x75u, 0x25u, 0x48u, 0xb2u, 0x52u, 0x7du, 0x23u, 0x22u, 0xd8u, 0x2fu,
    0x58u, 0x84u, 0x8eu, 0x4du, 0xffu, 0xd5u, 0x09u, 0xa4u, 0x31u, 0xc1u, 0x67u, 0x6au, 0xc7u, 0xc8u, 0x5bu, 0x00u,
};
inline constexpr uint8_t kSigInterpSrcMac[64] = {
    0x4cu, 0xa2u, 0x0fu, 0x46u, 0x05u, 0xccu, 0x5fu, 0xc5u, 0x89u, 0x7du, 0x2du, 0xe4u, 0x2du, 0xb2u, 0xb3u, 0x9bu,
    0x47u, 0x4cu, 0x8du, 0x25u, 0x94u, 0x8au, 0xc0u, 0xe7u, 0x38u, 0x1bu, 0xe3u, 0x7cu, 0x1eu, 0x2du, 0x27u, 0x85u,
    0xb4u, 0xbdu, 0xdfu, 0x17u, 0x39u, 0xb0u, 0x65u, 0x22u, 0xd4u, 0xd1u, 0x5eu, 0x93u, 0xcdu, 0xc5u, 0x11u, 0xfcu,
    0x2du, 0xecu, 0xa5u, 0x8cu, 0x03u, 0x49u, 0xaau, 0xb6u, 0x4eu, 0xbcu, 0xb1u, 0x64u, 0x1eu, 0x86u, 0xb6u, 0x00u,
};
inline constexpr uint8_t kSigInterpSrcIos[64] = {
    0x23u, 0x82u, 0xdfu, 0x19u, 0x00u, 0x2eu, 0x42u, 0xcdu, 0xb2u, 0xddu, 0xb2u, 0x67u, 0xe7u, 0x00u, 0xedu, 0x69u,
    0x32u, 0xadu, 0xd4u, 0x74u, 0xb9u, 0xa5u, 0xecu, 0x10u, 0xb1u, 0xd6u, 0x9cu, 0x88u, 0x63u, 0x4bu, 0x16u, 0xceu,
    0x90u, 0xbcu, 0xbfu, 0x7fu, 0x61u, 0x4eu, 0x84u, 0x5cu, 0x98u, 0xedu, 0x6bu, 0xa3u, 0xcdu, 0x39u, 0x3bu, 0x0cu,
    0x12u, 0x0eu, 0x0du, 0x4bu, 0x2bu, 0xe3u, 0x83u, 0xebu, 0xa8u, 0x45u, 0x8au, 0x29u, 0x63u, 0xe2u, 0x7fu, 0x07u,
};
inline constexpr uint8_t kSigSpoofDataWeb[64] = {
    0x56u, 0xbeu, 0x46u, 0x66u, 0x8bu, 0xb3u, 0xc7u, 0xdfu, 0x93u, 0x36u, 0xffu, 0x1fu, 0x65u, 0xd5u, 0xddu, 0xf5u,
    0x06u, 0xceu, 0xeau, 0xf5u, 0x5cu, 0x60u, 0x77u, 0x32u, 0xa0u, 0x9au, 0x42u, 0x8cu, 0x48u, 0x1bu, 0xffu, 0x2eu,
    0x75u, 0x9bu, 0xf7u, 0x07u, 0x00u, 0x82u, 0xcbu, 0xe8u, 0x53u, 0x4au, 0xcau, 0x5eu, 0xfdu, 0x7eu, 0x25u, 0x24u,
    0x26u, 0x91u, 0x5au, 0xb9u, 0xfbu, 0x75u, 0xacu, 0xd2u, 0xbbu, 0x35u, 0xe4u, 0xb8u, 0x45u, 0xf8u, 0x26u, 0x0au,
};
inline constexpr uint8_t kSigDowngradeWeb[64] = {
    0x3au, 0x44u, 0x24u, 0x7au, 0x5au, 0xc4u, 0x92u, 0xaau, 0x59u, 0xa0u, 0x25u, 0x9eu, 0x4au, 0x16u, 0x33u, 0x45u,
    0x5au, 0x1du, 0xebu, 0xacu, 0x23u, 0xf3u, 0x26u, 0xa9u, 0x2cu, 0xc1u, 0xb5u, 0x4cu, 0xd8u, 0x1au, 0x65u, 0x09u,
    0xd1u, 0x4fu, 0x65u, 0x3eu, 0x37u, 0x8cu, 0xb8u, 0x73u, 0x56u, 0xb7u, 0x52u, 0x0du, 0x27u, 0x00u, 0xbeu, 0xddu,
    0x8cu, 0x6fu, 0xe0u, 0xebu, 0x1fu, 0xdcu, 0xf2u, 0xebu, 0xf0u, 0x17u, 0x92u, 0x3du, 0xc9u, 0x35u, 0xa5u, 0x01u,
};
inline constexpr uint8_t kSigBadSchemaWeb[64] = {
    0x7fu, 0x01u, 0x44u, 0x3fu, 0x6cu, 0xfcu, 0x7fu, 0xb3u, 0x4au, 0xe2u, 0xfau, 0xb3u, 0xfau, 0xd1u, 0x9bu, 0x3eu,
    0x72u, 0x3bu, 0xedu, 0x2fu, 0x38u, 0x65u, 0xc0u, 0x47u, 0xa2u, 0xbfu, 0xd9u, 0x03u, 0x1du, 0xd5u, 0x74u, 0x3eu,
    0x1fu, 0xc4u, 0xc9u, 0x35u, 0x7fu, 0x09u, 0xc3u, 0x68u, 0x45u, 0x97u, 0xebu, 0xfeu, 0x88u, 0x21u, 0xe3u, 0x30u,
    0xbcu, 0x41u, 0xe4u, 0x67u, 0x8du, 0x1au, 0x92u, 0x8bu, 0x6cu, 0xfeu, 0x4fu, 0x9eu, 0x99u, 0x2au, 0xe1u, 0x00u,
};
inline constexpr uint8_t kSigBadEngAbiWeb[64] = {
    0x2du, 0x58u, 0x5fu, 0x77u, 0xa4u, 0xc3u, 0x3du, 0x97u, 0x36u, 0x5cu, 0xa7u, 0xfdu, 0x73u, 0x6bu, 0xfau, 0x8bu,
    0x9au, 0x69u, 0xe3u, 0x41u, 0x92u, 0x37u, 0x31u, 0x36u, 0xd0u, 0x4cu, 0x3eu, 0x33u, 0xffu, 0x84u, 0x2cu, 0x89u,
    0x92u, 0xc8u, 0xbfu, 0x7du, 0x80u, 0x66u, 0x31u, 0x74u, 0x9bu, 0xd5u, 0xd3u, 0xfdu, 0x0fu, 0x38u, 0x08u, 0xdcu,
    0xa0u, 0x65u, 0xd2u, 0xfcu, 0x29u, 0x78u, 0x15u, 0x4au, 0x51u, 0xa4u, 0x27u, 0x46u, 0xd1u, 0x81u, 0x2cu, 0x0eu,
};

Digest32 MakeDigest(const uint8_t src[32]) noexcept {
    Digest32 out{};
    memcpy(out.bytes, src, 32);
    return out;
}
PublicKey32 MakePubKey(const uint8_t src[32]) noexcept {
    PublicKey32 out{};
    memcpy(out.bytes, src, 32);
    return out;
}
Signature64 MakeSig(const uint8_t src[64]) noexcept {
    Signature64 out{};
    memcpy(out.bytes, src, 64);
    return out;
}

UpdateManifest BuildManifest(PlatformTarget platform, StringView abi, uint32_t engineAbi, uint64_t schemaHash,
                             uint32_t secVersion, uint32_t secFloor, UpdateKind kind, uint32_t repBit, StringView path,
                             Span<const uint8_t> payload, const uint8_t sigBytes[64]) noexcept {
    UpdateManifest m{};
    m.gameId = "com.novaengine.sust03";
    m.channel = "prod";
    m.platform = platform;
    m.abi = abi;
    m.engineAbiVersion = engineAbi;
    m.minRuntimeVersion = 1;
    m.schemaHash = schemaHash;
    m.featureHash = kFeatureHashOk;
    m.contentVersion = 2;
    m.securityVersion = secVersion;
    m.minSecurityVersionFloor = secFloor;
    m.updateKind = kind;
    m.requiredRepresentationBit = repBit;
    m.shellDigest = MakeDigest(kSust03ShellDigest);
    m.logicContentDigest = MakeDigest(kSust03LogicDigest);
    m.derivedDigest = MakeDigest(kSust03DerivedDigest);
    m.keyId = 1u;
    m.signature = MakeSig(sigBytes);
    m.itemCount = 1u;
    m.items[0].path = path;
    m.items[0].declaredKind = kind;
    m.items[0].representationBit = repBit;
    m.items[0].sizeBytes = payload.Size();
    m.items[0].sha256 = ComputeSha256(payload);
    return m;
}

} // namespace compat_vectors

StringName InternNameHelper(ClassDB& db, const char* name) noexcept {
    auto r = db.InternName(StringView(name));
    return r ? r.Value() : StringName();
}

bool AddPropHelper(ClassDB& db, TypeInfo& info, uint64_t stableId, const char* name, VariantType type,
                   const Variant& defVal, PropertyFlags flags, TypeGUID exactGuid = kInvalidTypeGuid) noexcept {
    PropertyInfo p;
    p.stableFieldId = stableId;
    p.name = InternNameHelper(db, name);
    p.variantType = type;
    p.exactTypeGuid = exactGuid;
    p.flags = flags;
    p.defaultValue = defVal;
    return p.name.IsValid() && info.properties.Reserve(info.properties.Size() + 1) && info.properties.TryPushBack(p);
}

bool AddEnumValHelper(ClassDB& db, EnumInfo& e, const char* name, int64_t val) noexcept {
    EnumValueInfo ev;
    ev.name = InternNameHelper(db, name);
    ev.value = val;
    return ev.name.IsValid() && e.values.Reserve(e.values.Size() + 1) && e.values.TryPushBack(ev);
}

bool BuildReflectionDb(ClassDB& db, uint32_t schemaVer, bool renameScore, bool addCombo, bool dropHp,
                       bool retypeScoreString, bool dropSaveFlag, bool renumberEnum, bool addEnumVal,
                       bool breakMethodSig, bool addTrailingDefaultParam) noexcept {
    EnumInfo modeEnum;
    modeEnum.enumGuid = 5001;
    modeEnum.name = InternNameHelper(db, "GameMode");
    modeEnum.values = Array<EnumValueInfo>(db.Allocator());
    if (!AddEnumValHelper(db, modeEnum, "Classic", 0) ||
        !AddEnumValHelper(db, modeEnum, "Arcade", renumberEnum ? 99 : 1)) {
        return false;
    }
    if (addEnumVal && !AddEnumValHelper(db, modeEnum, "Endless", 2)) {
        return false;
    }
    if (db.RegisterEnum(modeEnum).IsErr()) {
        return false;
    }

    TypeInfo player;
    player.typeGuid = 1001;
    player.name = InternNameHelper(db, "PlayerEntity");
    player.schemaVersion = schemaVer;
    player.size = 32;
    player.alignment = 8;
    player.properties = Array<PropertyInfo>(db.Allocator());
    player.methods = Array<MethodInfo>(db.Allocator());
    player.signals = Array<SignalInfo>(db.Allocator());

    const PropertyFlags saveObs =
        PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save | PropertyFlags::Observe;
    const PropertyFlags noSave = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Observe;

    if (retypeScoreString) {
        auto strDef = Variant::TryFromString(db.Allocator(), StringView("0"));
        if (!strDef || !AddPropHelper(db, player, 7, renameScore ? "total_score" : "score", VariantType::String,
                                      strDef.Value(), dropSaveFlag ? noSave : saveObs)) {
            return false;
        }
    } else {
        if (!AddPropHelper(db, player, 7, renameScore ? "total_score" : "score", VariantType::Int64,
                           Variant::FromInt64(0), dropSaveFlag ? noSave : saveObs)) {
            return false;
        }
    }
    if (!dropHp) {
        if (!AddPropHelper(db, player, 8, "hp", VariantType::Int64, Variant::FromInt64(100), saveObs)) {
            return false;
        }
    }
    if (addCombo) {
        if (!AddPropHelper(db, player, 9, "combo", VariantType::Int64, Variant::FromInt64(1), saveObs)) {
            return false;
        }
    }

    MethodInfo applyScore;
    applyScore.name = InternNameHelper(db, "ApplyScore");
    applyScore.returnType = VariantType::Int64;
    applyScore.parameters = Array<ParameterInfo>(db.Allocator());
    {
        ParameterInfo p0;
        p0.name = InternNameHelper(db, "delta");
        p0.variantType = breakMethodSig ? VariantType::Float64 : VariantType::Int64;
        if (!applyScore.parameters.Reserve(2) || !applyScore.parameters.TryPushBack(p0)) {
            return false;
        }
    }
    if (addTrailingDefaultParam) {
        ParameterInfo p1;
        p1.name = InternNameHelper(db, "multiplier");
        p1.variantType = VariantType::Int64;
        p1.hasDefaultValue = true;
        p1.defaultValue = Variant::FromInt64(1);
        if (!applyScore.parameters.TryPushBack(p1)) {
            return false;
        }
    }
    if (!player.methods.Reserve(1) || !player.methods.TryPushBack(std::move(applyScore))) {
        return false;
    }

    SignalInfo sig;
    sig.name = InternNameHelper(db, "OnScoreChanged");
    sig.payloadFields = Array<ParameterInfo>(db.Allocator());
    {
        ParameterInfo sp;
        sp.name = InternNameHelper(db, "score");
        sp.variantType = VariantType::Int64;
        if (!sig.payloadFields.Reserve(1) || !sig.payloadFields.TryPushBack(sp)) {
            return false;
        }
    }
    if (!player.signals.Reserve(1) || !player.signals.TryPushBack(std::move(sig))) {
        return false;
    }

    return db.RegisterType(player).IsOk();
}

void WriteLe(uint8_t* dst, uint64_t val, unsigned bytes) noexcept {
    for (unsigned i = 0; i < bytes; ++i) {
        dst[i] = static_cast<uint8_t>((val >> (8u * i)) & 0xFFu);
    }
}

void Case03CompatibilityMatrix(TestContext& ctx) noexcept {
    HeapAllocator heap;
    const AllocatorContext alloc = heap.Context();

    /* ---- 3A: Reflection ClassDB::CheckCompatibilityWith & ValidateReflectionAbi ---- */
    {
        ClassDB dbV1(alloc);
        ClassDB dbV2SameShape(alloc);
        ClassDB dbV2Compat(alloc);
        ClassDB dbDropProp(alloc);
        ClassDB dbRetypeProp(alloc);
        ClassDB dbDropSave(alloc);
        ClassDB dbRenumberEnum(alloc);
        ClassDB dbBreakMethod(alloc);

        SUST03_CHECK(ctx, BuildReflectionDb(dbV1, 1, false, false, false, false, false, false, false, false, false));
        SUST03_CHECK(ctx, BuildReflectionDb(dbV2SameShape, 2, false, false, false, false, false, false, false, false, false));
        SUST03_CHECK(ctx, BuildReflectionDb(dbV2Compat, 2, true, true, false, false, false, false, true, false, true));
        SUST03_CHECK(ctx, BuildReflectionDb(dbDropProp, 2, false, false, true, false, false, false, false, false, false));
        SUST03_CHECK(ctx, BuildReflectionDb(dbRetypeProp, 2, false, false, false, true, false, false, false, false, false));
        SUST03_CHECK(ctx, BuildReflectionDb(dbDropSave, 2, false, false, false, false, true, false, false, false, false));
        SUST03_CHECK(ctx, BuildReflectionDb(dbRenumberEnum, 2, false, false, false, false, false, true, false, false, false));
        SUST03_CHECK(ctx, BuildReflectionDb(dbBreakMethod, 2, false, false, false, false, false, false, false, true, false));

        /* Compatible evolution v1 -> v2 passes; schema hashes deterministic and distinct */
        SUST03_CHECK(ctx, dbV2Compat.CheckCompatibilityWith(dbV1).IsOk());
        auto h1a = dbV1.ComputeSchemaHash();
        auto h1b = dbV1.ComputeSchemaHash();
        auto h2 = dbV2Compat.ComputeSchemaHash();
        SUST03_CHECK(ctx, h1a.IsOk() && h1b.IsOk() && h2.IsOk() && h1a.Value() == h1b.Value() &&
                              h1a.Value() != h2.Value());

        /* Incompatible regressions rejected */
        auto downgrade = dbV1.CheckCompatibilityWith(dbV2SameShape);
        SUST03_CHECK(ctx, downgrade.IsErr() && downgrade.Code() == ErrorCode::VersionMismatch);
        auto missingEnumVal = dbV1.CheckCompatibilityWith(dbV2Compat);
        SUST03_CHECK(ctx, missingEnumVal.IsErr() && missingEnumVal.Code() == ErrorCode::IncompatibleContent);
        SUST03_CHECK(ctx, dbDropProp.CheckCompatibilityWith(dbV1).Code() == ErrorCode::IncompatibleContent);
        SUST03_CHECK(ctx, dbRetypeProp.CheckCompatibilityWith(dbV1).Code() == ErrorCode::IncompatibleContent);
        SUST03_CHECK(ctx, dbDropSave.CheckCompatibilityWith(dbV1).Code() == ErrorCode::IncompatibleContent);
        SUST03_CHECK(ctx, dbRenumberEnum.CheckCompatibilityWith(dbV1).Code() == ErrorCode::IncompatibleContent);
        SUST03_CHECK(ctx, dbBreakMethod.CheckCompatibilityWith(dbV1).Code() == ErrorCode::IncompatibleContent);

        /* Reflection ABI header validation */
        SUST03_CHECK(ctx, ValidateReflectionAbi(kApiSchemaVersion, kReflectionAbiMajor, kReflectionAbiMinor).IsOk());
        SUST03_CHECK(ctx, ValidateReflectionAbi(kApiSchemaVersion + 1u, kReflectionAbiMajor, kReflectionAbiMinor)
                              .Code() == ErrorCode::VersionMismatch);
        SUST03_CHECK(ctx, ValidateReflectionAbi(kApiSchemaVersion, kReflectionAbiMajor + 1u, kReflectionAbiMinor)
                              .Code() == ErrorCode::VersionMismatch);
        SUST03_CHECK(ctx, ValidateReflectionAbi(kApiSchemaVersion, kReflectionAbiMajor, kReflectionAbiMinor + 1u)
                              .Code() == ErrorCode::VersionMismatch);
    }

    /* ---- 3B: Script Profile Matrix (Interpreter vs AOT via nova_packaging) ---- */
    {
        /* Profile x Platform representation masks (post-ADR-0020 Web-first + retired target rejection) */
        const uint32_t aotWeb =
            DefaultAllowedRepresentations(FeatureProfileId::Release2DWebStatic, PlatformTarget::Web);
        const uint32_t interpWeb =
            DefaultAllowedRepresentations(FeatureProfileId::Release2DWebSource, PlatformTarget::Web);
        const uint32_t interpIos =
            DefaultAllowedRepresentations(FeatureProfileId::Release2DWebSource, PlatformTarget::IOS);
        const uint32_t devMac = DefaultAllowedRepresentations(FeatureProfileId::DevDesktop, PlatformTarget::MacOS);
        const uint32_t mobileAot =
            DefaultAllowedRepresentations(FeatureProfileId::Release2DMobile, PlatformTarget::Android);

        SUST03_CHECK(ctx, (aotWeb & kRepStaticAotOnly) != 0u && (aotWeb & kRepSourceScript) == 0u);
        SUST03_CHECK(ctx, (interpWeb & kRepSourceScript) != 0u && (interpWeb & kRepStaticAotOnly) != 0u);
        SUST03_CHECK(ctx, (interpIos & kRepSourceScript) == 0u); /* iOS enforces static AOT only */
        SUST03_CHECK(ctx, (devMac & (kRepSourceScript | kRepWasmModule | kRepSerializedProgram)) ==
                              (kRepSourceScript | kRepWasmModule | kRepSerializedProgram));
        SUST03_CHECK(ctx, (mobileAot & kRepStaticAotOnly) != 0u && (mobileAot & kRepSourceScript) == 0u);
        SUST03_CHECK(ctx, DefaultAllowedRepresentations(FeatureProfileId::Release2DWebStatic, PlatformTarget::MinigameWx) == 0u);
        SUST03_CHECK(ctx, DefaultAllowedRepresentations(FeatureProfileId::Release2DWebStatic, PlatformTarget::MinigameTt) == 0u);
        SUST03_CHECK(ctx, DefaultAllowedRepresentations(FeatureProfileId::DevDesktop, PlatformTarget::Windows) == 0u);

        ReleaseKeyRing ring;
        ring.Reset();
        SUST03_CHECK(ctx, ring.RegisterKey(1u, compat_vectors::MakePubKey(compat_vectors::kSust03PubKey)) ==
                              ErrorCode::Ok);

        const char* dataText = "{\"level\":1,\"score_mul\":1}";
        const char* srcText = "def score_delta() : int { return 20; }";
        const char* spoofText = "def hack() : int { return 999; }";
        const Span<const uint8_t> dataSpan(reinterpret_cast<const uint8_t*>(dataText), strlen(dataText));
        const Span<const uint8_t> srcSpan(reinterpret_cast<const uint8_t*>(srcText), strlen(srcText));
        const Span<const uint8_t> spoofSpan(reinterpret_cast<const uint8_t*>(spoofText), strlen(spoofText));

        auto makeCaps = [](FeatureProfileId profile, PlatformTarget platform, StringView abi, bool allowLogic) {
            ShellCapabilities c{};
            c.gameId = "com.novaengine.sust03";
            c.channel = "prod";
            c.platform = platform;
            c.abi = abi;
            c.engineAbiVersion = 1;
            c.runtimeVersion = 2;
            c.featureProfile = profile;
            c.allowedRepresentationsMask = DefaultAllowedRepresentations(profile, platform);
            c.allowRemoteLogicUpdate = allowLogic;
            c.minSecurityVersion = 2;
            c.schemaHash = compat_vectors::kSchemaHashOk;
            c.featureHash = compat_vectors::kFeatureHashOk;
            return c;
        };

        /* AOT static profile: accepts DataOnly on Web, rejects SourceScript (even if allowRemoteLogicUpdate=true) */
        const ShellCapabilities aotCapsClosed =
            makeCaps(FeatureProfileId::Release2DWebStatic, PlatformTarget::Web, "wasm32", false);
        const ShellCapabilities aotCapsOpen =
            makeCaps(FeatureProfileId::Release2DWebStatic, PlatformTarget::Web, "wasm32", true);
        const UpdateManifest dataManifest = compat_vectors::BuildManifest(
            PlatformTarget::Web, "wasm32", 1, compat_vectors::kSchemaHashOk, 2, 2, UpdateKind::DataContent,
            kRepDataOnly, "assets/level.json", dataSpan, compat_vectors::kSigAotDataWeb);
        const UpdatePayloadData dataPayloads[1] = {{dataSpan}};
        SUST03_CHECK(ctx, VerifyContentUpdate(aotCapsClosed, ring, dataManifest, Span<const UpdatePayloadData>(dataPayloads, 1))
                              .accepted);

        /* Retired ADR-0020 targets explicitly rejected with UnsupportedPlatform */
        const PlatformTarget retiredTargets[3] = {
            PlatformTarget::MinigameWx, PlatformTarget::MinigameTt, PlatformTarget::Windows,
        };
        for (size_t i = 0; i < 3u; ++i) {
            UpdateManifest retiredM = dataManifest;
            retiredM.platform = retiredTargets[i];
            SUST03_CHECK(ctx, VerifyContentUpdate(aotCapsClosed, ring, retiredM, Span<const UpdatePayloadData>(dataPayloads, 1))
                                  .reason == VerifyRejectionReason::UnsupportedPlatform);
        }

        const UpdateManifest srcWebManifest = compat_vectors::BuildManifest(
            PlatformTarget::Web, "wasm32", 1, compat_vectors::kSchemaHashOk, 2, 2, UpdateKind::ExecutableLogic,
            kRepSourceScript, "scripts/rules_v2.das", srcSpan, compat_vectors::kSigInterpSrcWeb);
        const UpdatePayloadData srcPayloads[1] = {{srcSpan}};
        SUST03_CHECK(ctx, VerifyContentUpdate(aotCapsClosed, ring, srcWebManifest, Span<const UpdatePayloadData>(srcPayloads, 1))
                              .reason == VerifyRejectionReason::RemoteLogicDisallowed);
        SUST03_CHECK(ctx, VerifyContentUpdate(aotCapsOpen, ring, srcWebManifest, Span<const UpdatePayloadData>(srcPayloads, 1))
                              .reason == VerifyRejectionReason::UnsupportedRepresentation);

        /* Interpreter source profile: accepts signed SourceScript on Web & DevDesktop macOS, rejects on iOS */
        const ShellCapabilities interpWebCaps =
            makeCaps(FeatureProfileId::Release2DWebSource, PlatformTarget::Web, "wasm32", true);
        SUST03_CHECK(ctx, VerifyContentUpdate(interpWebCaps, ring, srcWebManifest, Span<const UpdatePayloadData>(srcPayloads, 1))
                              .accepted);

        const ShellCapabilities devMacCaps =
            makeCaps(FeatureProfileId::DevDesktop, PlatformTarget::MacOS, "arm64", true);
        const UpdateManifest srcMacManifest = compat_vectors::BuildManifest(
            PlatformTarget::MacOS, "arm64", 1, compat_vectors::kSchemaHashOk, 2, 2, UpdateKind::ExecutableLogic,
            kRepSourceScript, "scripts/rules_v2.das", srcSpan, compat_vectors::kSigInterpSrcMac);
        SUST03_CHECK(ctx, VerifyContentUpdate(devMacCaps, ring, srcMacManifest, Span<const UpdatePayloadData>(srcPayloads, 1))
                              .accepted);

        const ShellCapabilities interpIosCaps =
            makeCaps(FeatureProfileId::Release2DWebSource, PlatformTarget::IOS, "arm64", true);
        const UpdateManifest srcIosManifest = compat_vectors::BuildManifest(
            PlatformTarget::IOS, "arm64", 1, compat_vectors::kSchemaHashOk, 2, 2, UpdateKind::ExecutableLogic,
            kRepSourceScript, "scripts/rules_v2.das", srcSpan, compat_vectors::kSigInterpSrcIos);
        SUST03_CHECK(ctx, VerifyContentUpdate(interpIosCaps, ring, srcIosManifest, Span<const UpdatePayloadData>(srcPayloads, 1))
                              .reason == VerifyRejectionReason::UnsupportedRepresentation);

        /* Disguised script in data payload, security downgrade, schema hash mismatch, engine ABI mismatch */
        const UpdateManifest spoofManifest = compat_vectors::BuildManifest(
            PlatformTarget::Web, "wasm32", 1, compat_vectors::kSchemaHashOk, 2, 2, UpdateKind::DataContent,
            kRepDataOnly, "assets/fake_table.json", spoofSpan, compat_vectors::kSigSpoofDataWeb);
        const UpdatePayloadData spoofPayloads[1] = {{spoofSpan}};
        const auto spoofRep =
            VerifyContentUpdate(aotCapsClosed, ring, spoofManifest, Span<const UpdatePayloadData>(spoofPayloads, 1));
        SUST03_CHECK(ctx, !spoofRep.accepted && spoofRep.reason == VerifyRejectionReason::SpoofedExecutableExtension &&
                              spoofRep.detectedMagic == ExecutableMagicKind::DaScriptSource);

        const UpdateManifest downManifest = compat_vectors::BuildManifest(
            PlatformTarget::Web, "wasm32", 1, compat_vectors::kSchemaHashOk, 1, 1, UpdateKind::DataContent,
            kRepDataOnly, "assets/level.json", dataSpan, compat_vectors::kSigDowngradeWeb);
        SUST03_CHECK(ctx, VerifyContentUpdate(aotCapsClosed, ring, downManifest, Span<const UpdatePayloadData>(dataPayloads, 1))
                              .reason == VerifyRejectionReason::SecurityVersionDowngrade);

        const UpdateManifest badSchemaManifest = compat_vectors::BuildManifest(
            PlatformTarget::Web, "wasm32", 1, compat_vectors::kSchemaHashBad, 2, 2, UpdateKind::ExecutableLogic,
            kRepSourceScript, "scripts/rules_v2.das", srcSpan, compat_vectors::kSigBadSchemaWeb);
        SUST03_CHECK(ctx, VerifyContentUpdate(interpWebCaps, ring, badSchemaManifest, Span<const UpdatePayloadData>(srcPayloads, 1))
                              .reason == VerifyRejectionReason::SchemaHashMismatch);

        const UpdateManifest badAbiManifest = compat_vectors::BuildManifest(
            PlatformTarget::Web, "wasm32", 2, compat_vectors::kSchemaHashOk, 2, 2, UpdateKind::ExecutableLogic,
            kRepSourceScript, "scripts/rules_v2.das", srcSpan, compat_vectors::kSigBadEngAbiWeb);
        SUST03_CHECK(ctx, VerifyContentUpdate(interpWebCaps, ring, badAbiManifest, Span<const UpdatePayloadData>(srcPayloads, 1))
                              .reason == VerifyRejectionReason::EngineAbiMismatch);
    }

    /* ---- 3C: Resource Binary Format & Version Header Matrix (nova_cook_reader) ---- */
    {
        /* Construct valid NRG1 texture (2x2), NAT1 atlas (4x4, 1 tile), NPF1 prefab (v1, 1 Int64 field) */
        uint8_t texBuf[24]{};
        memcpy(texBuf, "NRG1", 4);
        WriteLe(texBuf + 4, 2, 2);
        WriteLe(texBuf + 6, 2, 2);
        for (size_t i = 0; i < 4; ++i) {
            texBuf[8 + i * 4 + 0] = 0xFFu;
            texBuf[8 + i * 4 + 1] = 0x00u;
            texBuf[8 + i * 4 + 2] = 0x80u;
            texBuf[8 + i * 4 + 3] = 0xFFu;
        }

        uint8_t atlasBuf[96]{};
        memcpy(atlasBuf, "NAT1", 4);
        WriteLe(atlasBuf + 4, 4, 2);
        WriteLe(atlasBuf + 6, 4, 2);
        WriteLe(atlasBuf + 8, 1, 4);  /* premultiplied = 1 */
        WriteLe(atlasBuf + 12, 1, 4); /* tile count = 1 */
        WriteLe(atlasBuf + 16, UINT64_C(0x1001), 8);
        WriteLe(atlasBuf + 24, 1, 2);
        WriteLe(atlasBuf + 26, 1, 2);
        WriteLe(atlasBuf + 28, 2, 2);
        WriteLe(atlasBuf + 30, 2, 2);
        for (size_t i = 0; i < 16; ++i) {
            atlasBuf[32 + i * 4 + 0] = 0x11u;
            atlasBuf[32 + i * 4 + 1] = 0x22u;
            atlasBuf[32 + i * 4 + 2] = 0x33u;
            atlasBuf[32 + i * 4 + 3] = 0xFFu;
        }

        uint8_t prefabBuf[42]{};
        memcpy(prefabBuf, "NPF1", 4);
        WriteLe(prefabBuf + 4, 0, 8);  /* base = 0 */
        WriteLe(prefabBuf + 12, 1, 4); /* version = 1 */
        WriteLe(prefabBuf + 16, 1, 4); /* field count = 1 */
        WriteLe(prefabBuf + 20, 7, 8); /* stableFieldId = 7 */
        prefabBuf[28] = 2u;            /* FieldType::Integer */
        prefabBuf[29] = 0u;            /* overridden = false */
        WriteLe(prefabBuf + 30, 8, 4); /* value len = 8 */
        WriteLe(prefabBuf + 34, 42, 8);

        static const char kManifestWebGl2[] =
            "{\"assets\":["
            "{\"dependencies\":[],\"format\":\"RGBA8\",\"guid\":\"0000000000001001\","
            "\"key\":\"0000000000000000000000000000000000000000000000000000000000000001\","
            "\"sha256\":\"c4e7548589ce941f653609554cc47f876a7d88f2f09a3a3e98d7899c34249297\","
            "\"size\":24,\"type\":\"Texture\"},"
            "{\"dependencies\":[\"0000000000001001\"],\"format\":\"RGBA8\",\"guid\":\"0000000000001002\","
            "\"key\":\"0000000000000000000000000000000000000000000000000000000000000002\","
            "\"sha256\":\"2ace345bc1951bec9f116ad3b921dddc4492b6d56ebca40fc3fe35907ce5096e\","
            "\"size\":96,\"type\":\"Atlas\"},"
            "{\"dependencies\":[],\"format\":\"NPF1\",\"guid\":\"0000000000001003\","
            "\"key\":\"0000000000000000000000000000000000000000000000000000000000000003\","
            "\"sha256\":\"cd8849f2cae6fd9db62edce370d65fff5d968b5324cbb946533a6951eecdb3a1\","
            "\"size\":42,\"type\":\"Prefab\"}"
            "],\"profile\":\"web_webgl2\",\"schema\":1,"
            "\"tree\":\"1111111111111111111111111111111111111111111111111111111111111111\"}";

        static const char kManifestSchemaV2Bad[] =
            "{\"assets\":["
            "{\"dependencies\":[],\"format\":\"NPF1\",\"guid\":\"0000000000001003\","
            "\"key\":\"0000000000000000000000000000000000000000000000000000000000000003\","
            "\"sha256\":\"cd8849f2cae6fd9db62edce370d65fff5d968b5324cbb946533a6951eecdb3a1\","
            "\"size\":42,\"type\":\"Prefab\"}"
            "],\"profile\":\"web_webgl2\",\"schema\":2,"
            "\"tree\":\"1111111111111111111111111111111111111111111111111111111111111111\"}";

        static const char kManifestWrongFormat[] =
            "{\"assets\":["
            "{\"dependencies\":[],\"format\":\"BGRA8\",\"guid\":\"0000000000001001\","
            "\"key\":\"0000000000000000000000000000000000000000000000000000000000000001\","
            "\"sha256\":\"c4e7548589ce941f653609554cc47f876a7d88f2f09a3a3e98d7899c34249297\","
            "\"size\":24,\"type\":\"Texture\"}"
            "],\"profile\":\"web_webgl2\",\"schema\":1,"
            "\"tree\":\"1111111111111111111111111111111111111111111111111111111111111111\"}";

        auto bundleRes = CookedBundle::Parse(alloc, StringView(kManifestWebGl2));
        SUST03_CHECK(ctx, bundleRes.IsOk());
        if (bundleRes) {
            const CookedBundle& activeBundle = bundleRes.Value();
            SUST03_CHECK(ctx, activeBundle.Entries().Size() == 3u);
            SUST03_CHECK(ctx, activeBundle.Verify(0x1001u, Bytes(texBuf, sizeof(texBuf))).IsOk());
            SUST03_CHECK(ctx, activeBundle.Verify(0x1002u, Bytes(atlasBuf, sizeof(atlasBuf))).IsOk());
            SUST03_CHECK(ctx, activeBundle.Verify(0x1003u, Bytes(prefabBuf, sizeof(prefabBuf))).IsOk());

            /* Verify binary parser readings */
            auto atlasParsed = AtlasView::Parse(Bytes(atlasBuf, sizeof(atlasBuf)));
            SUST03_CHECK(ctx, atlasParsed.IsOk() && atlasParsed.Value().Width() == 4u &&
                                  atlasParsed.Value().Find(0x1001u).IsOk());
            auto prefabParsed = PrefabView::Parse(Bytes(prefabBuf, sizeof(prefabBuf)));
            SUST03_CHECK(ctx, prefabParsed.IsOk() && prefabParsed.Value().Version() == 1u);
            if (prefabParsed) {
                auto f = prefabParsed.Value().Find(7u);
                SUST03_CHECK(ctx, f.IsOk() && f.Value().Integer().IsOk() && f.Value().Integer().Value() == 42);
            }

            /* Reject unsupported manifest schema v2 & profile pixel-format mismatch while keeping active bundle valid */
            SUST03_CHECK(ctx, CookedBundle::Parse(alloc, StringView(kManifestSchemaV2Bad)).Code() ==
                                  ErrorCode::IncompatibleContent);
            SUST03_CHECK(ctx, CookedBundle::Parse(alloc, StringView(kManifestWrongFormat)).Code() ==
                                  ErrorCode::IncompatibleContent);

            /* Reject wrong binary version headers: NRG2, NAT2, NPF2, prefab version=0, truncated & tampered bytes */
            uint8_t badTex[24];
            memcpy(badTex, texBuf, sizeof(texBuf));
            badTex[3] = '2'; /* NRG2 */
            SUST03_CHECK(ctx, activeBundle.Verify(0x1001u, Bytes(badTex, sizeof(badTex))).Code() ==
                                  ErrorCode::IncompatibleContent);

            uint8_t badAtlas[96];
            memcpy(badAtlas, atlasBuf, sizeof(atlasBuf));
            badAtlas[3] = '2'; /* NAT2 */
            SUST03_CHECK(ctx, AtlasView::Parse(Bytes(badAtlas, sizeof(badAtlas))).Code() ==
                                  ErrorCode::IncompatibleContent);

            uint8_t badPrefabMagic[42];
            memcpy(badPrefabMagic, prefabBuf, sizeof(prefabBuf));
            badPrefabMagic[3] = '2'; /* NPF2 */
            SUST03_CHECK(ctx, PrefabView::Parse(Bytes(badPrefabMagic, sizeof(badPrefabMagic))).Code() ==
                                  ErrorCode::IncompatibleContent);

            uint8_t badPrefabVer0[42];
            memcpy(badPrefabVer0, prefabBuf, sizeof(prefabBuf));
            WriteLe(badPrefabVer0 + 12, 0, 4); /* version == 0 rejected */
            SUST03_CHECK(ctx, PrefabView::Parse(Bytes(badPrefabVer0, sizeof(badPrefabVer0))).Code() ==
                                  ErrorCode::IncompatibleContent);

            SUST03_CHECK(ctx, PrefabView::Parse(Bytes(prefabBuf, 12)).Code() == ErrorCode::IncompatibleContent);
            SUST03_CHECK(ctx, AtlasView::Parse(Bytes(atlasBuf, 10)).Code() == ErrorCode::IncompatibleContent);

            /* Active bundle remains fully operational after all rejections */
            SUST03_CHECK(ctx, activeBundle.Verify(0x1003u, Bytes(prefabBuf, sizeof(prefabBuf))).IsOk());
        }
    }

    SUST03_CHECK(ctx, heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
    printf("SUST03_CASE03 reflection_compat=OK script_profiles=OK asset_headers=OK leaks=%llu\n",
           static_cast<unsigned long long>(heap.ActiveCount()));
}

/* ========================================================================= */
/* CASE 4: REC-10 Hot-Reload Migration Interruption, Recovery & Publish-Once */
/* ========================================================================= */
constexpr MethodSignature kSustClickSig{1, VariantType::Int64, VariantType::Int64};
constexpr MethodSignature kSustSignalSig{2, VariantType::Int64, VariantType::Int64};
constexpr uint64_t kSustScoreField = 7;
constexpr uint64_t kSustSignalField = 8;
constexpr uint64_t kSustComboField = 9;
constexpr uint64_t kSustLegacyField = 10;

struct SustProgramCounters {
    uint32_t bindCalls = 0;
    uint32_t clickCalls = 0;
    uint32_t signalCalls = 0;
    uint32_t destroyed = 0;
};

class SustRuleProgram final : public IReloadProgram {
public:
    SustRuleProgram(ProgramId id, const StateSchema& schema, int64_t clickDelta, SustProgramCounters* counters) noexcept
        : m_id(id), m_schema(&schema), m_clickDelta(clickDelta), m_counters(counters) {}
    ~SustRuleProgram() override {
        if (m_counters != nullptr) {
            ++m_counters->destroyed;
        }
    }

    ProgramId Id() const noexcept override { return m_id; }
    const StateSchema& Schema() const noexcept override { return *m_schema; }
    bool SupportsMethod(const MethodSignature& sig) const noexcept override {
        return sig == kSustClickSig || sig == kSustSignalSig;
    }
    Result<void> Bind(ReloadDiagnostic&) noexcept override {
        if (m_counters != nullptr) {
            ++m_counters->bindCalls;
        }
        return Result<void>::Success();
    }
    Result<int32_t> Invoke(StateInstance& state, const MethodSignature& sig, int32_t arg,
                           ReloadDiagnostic& diagnostic) noexcept override {
        if (!SupportsMethod(sig)) {
            return Result<int32_t>::Failure(Error{ErrorCode::IncompatibleContent, StringView("SustRule"),
                                                  StringView("unsupported method"), 0});
        }
        const uint64_t fieldId = (sig == kSustClickSig) ? kSustScoreField : kSustSignalField;
        const Variant* cur = state.Find(fieldId);
        int64_t val = 0;
        if (cur == nullptr || !cur->TryGetInt64(val)) {
            return Result<int32_t>::Failure(Error{ErrorCode::InvalidState, StringView("SustRule"),
                                                  StringView("missing int field"), 0});
        }
        val += (sig == kSustClickSig) ? m_clickDelta : static_cast<int64_t>(arg);
        auto setRes = state.Set(fieldId, Variant::FromInt64(val), &diagnostic);
        if (!setRes) {
            return setRes.GetError();
        }
        if (m_counters != nullptr) {
            if (sig == kSustClickSig) {
                ++m_counters->clickCalls;
            } else {
                ++m_counters->signalCalls;
            }
        }
        return Result<int32_t>::Success(static_cast<int32_t>(val));
    }

private:
    ProgramId m_id = 0;
    const StateSchema* m_schema = nullptr;
    int64_t m_clickDelta = 10;
    SustProgramCounters* m_counters = nullptr;
};

struct AllocProgramDeleter {
    AllocatorContext allocator;
};

Unique<IReloadProgram> MakeTrackedProgram(AllocatorContext alloc, ProgramId id, const StateSchema& schema,
                                          int64_t clickDelta, SustProgramCounters* counters) noexcept {
    void* mem = alloc.AllocateRaw(sizeof(SustRuleProgram), alignof(SustRuleProgram));
    if (mem == nullptr) {
        return Unique<IReloadProgram>();
    }
    auto* obj = new (mem) SustRuleProgram(id, schema, clickDelta, counters);
    auto* ctxCopy = static_cast<AllocProgramDeleter*>(
        alloc.AllocateRaw(sizeof(AllocProgramDeleter), alignof(AllocProgramDeleter)));
    if (ctxCopy == nullptr) {
        obj->~SustRuleProgram();
        alloc.DeallocateRaw(mem, sizeof(SustRuleProgram), alignof(SustRuleProgram));
        return Unique<IReloadProgram>();
    }
    ctxCopy->allocator = alloc;
    return Unique<IReloadProgram>(
        obj,
        [](IReloadProgram* ptr, void* user) noexcept {
            auto* d = static_cast<AllocProgramDeleter*>(user);
            AllocatorContext a = d->allocator;
            ptr->~IReloadProgram();
            a.DeallocateRaw(ptr, sizeof(SustRuleProgram), alignof(SustRuleProgram));
            a.DeallocateRaw(d, sizeof(AllocProgramDeleter), alignof(AllocProgramDeleter));
        },
        ctxCopy);
}

struct SustFactoryProfile {
    ProgramId id = 0;
    const StateSchema* schema = nullptr;
    int64_t clickDelta = 20;
    SustProgramCounters* counters = nullptr;
};

struct SustFactoryContext {
    AllocatorContext allocator{};
    SustFactoryProfile profiles[4]{};
    uint32_t count = 0;
    uint32_t prepareCalls = 0;
    FaultInjectingAllocator* faultAlloc = nullptr;
    bool armOomOnProgram300 = false;
    uint32_t oomAfterAllocs = 0;

    void Set(uint32_t idx, ProgramId id, const StateSchema* schema, int64_t delta, SustProgramCounters* c) noexcept {
        profiles[idx] = {id, schema, delta, c};
        if (idx + 1u > count) {
            count = idx + 1u;
        }
    }
};

Result<Unique<IReloadProgram>> SustPrepareFn(void* rawCtx, ProgramId id, uint64_t, ReloadDiagnostic&) noexcept {
    auto* ctx = static_cast<SustFactoryContext*>(rawCtx);
    ++ctx->prepareCalls;
    for (uint32_t i = 0; i < ctx->count; ++i) {
        if (ctx->profiles[i].id == id) {
            auto prog = MakeTrackedProgram(ctx->allocator, id, *ctx->profiles[i].schema, ctx->profiles[i].clickDelta,
                                           ctx->profiles[i].counters);
            if (!prog) {
                return Result<Unique<IReloadProgram>>::Failure(
                    Error{ErrorCode::OutOfMemory, StringView("SustFactory"), StringView("program alloc"), 0});
            }
            /* After the last candidate program (300) is prepared, arm OOM so failure strikes MID-MIGRATION! */
            if (ctx->armOomOnProgram300 && id == 300u && ctx->faultAlloc != nullptr) {
                ctx->faultAlloc->ArmFailAfter(ctx->oomAfterAllocs);
            }
            return Result<Unique<IReloadProgram>>::Success(std::move(prog));
        }
    }
    return Result<Unique<IReloadProgram>>::Failure(
        Error{ErrorCode::NotFound, StringView("SustFactory"), StringView("unknown program"), 0});
}

bool CheckFieldInt(const StateInstance* st, uint64_t fieldId, int64_t expected) noexcept {
    if (st == nullptr) {
        return false;
    }
    const Variant* v = st->Find(fieldId);
    int64_t val = 0;
    return v != nullptr && v->TryGetInt64(val) && val == expected;
}

bool BuildStateSchemaVariant(AllocatorContext alloc, StateSchema& out, bool v2, bool badScoreString) noexcept {
    ClassDB db(alloc);
    TypeInfo info;
    info.typeGuid = 1001;
    info.name = InternNameHelper(db, v2 ? "PlayerV2" : "PlayerV1");
    info.schemaVersion = v2 ? 2u : 1u;
    info.size = 32;
    info.alignment = 8;
    info.properties = Array<PropertyInfo>(alloc);
    const PropertyFlags saveObs =
        PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save | PropertyFlags::Observe;
    if (badScoreString) {
        auto s = Variant::TryFromString(alloc, StringView("bad"));
        if (!s || !AddPropHelper(db, info, kSustScoreField, "score", VariantType::String, s.Value(), saveObs) ||
            !AddPropHelper(db, info, kSustSignalField, "signal_count", VariantType::Int64, Variant::FromInt64(0),
                           saveObs)) {
            return false;
        }
    } else if (v2) {
        /* Place new field combo BEFORE renamed total_score to prove matching uses stableFieldId only */
        info.tombstoneFieldIds = Array<uint64_t>(alloc);
        if (!info.tombstoneFieldIds.Reserve(1) || !info.tombstoneFieldIds.TryPushBack(kSustLegacyField)) {
            return false;
        }
        if (!AddPropHelper(db, info, kSustComboField, "combo", VariantType::Int64, Variant::FromInt64(1), saveObs) ||
            !AddPropHelper(db, info, kSustScoreField, "total_score", VariantType::Int64, Variant::FromInt64(0),
                           saveObs) ||
            !AddPropHelper(db, info, kSustSignalField, "signal_count", VariantType::Int64, Variant::FromInt64(0),
                           saveObs)) {
            return false;
        }
    } else {
        if (!AddPropHelper(db, info, kSustScoreField, "score", VariantType::Int64, Variant::FromInt64(0), saveObs) ||
            !AddPropHelper(db, info, kSustSignalField, "signal_count", VariantType::Int64, Variant::FromInt64(0),
                           saveObs) ||
            !AddPropHelper(db, info, kSustLegacyField, "legacy_bonus", VariantType::Int64, Variant::FromInt64(5),
                           saveObs)) {
            return false;
        }
    }
    if (db.RegisterType(info).IsErr()) {
        return false;
    }
    ReloadDiagnostic diag{};
    auto built = BuildStateSchemaFromType(alloc, db, 1001, &diag);
    if (!built) {
        return false;
    }
    out = std::move(built.Value());
    return true;
}

void Case04Rec10MigrationInterruptionAndRecovery(TestContext& ctx) noexcept {
    FaultInjectingAllocator faultAlloc;
    const AllocatorContext alloc = faultAlloc.Context();

    {
        StateSchema schemaV1(alloc);
        StateSchema schemaV2(alloc);
        StateSchema schemaBadType(alloc);
        SUST03_CHECK(ctx, BuildStateSchemaVariant(alloc, schemaV1, false, false));
        SUST03_CHECK(ctx, BuildStateSchemaVariant(alloc, schemaV2, true, false));
        SUST03_CHECK(ctx, BuildStateSchemaVariant(alloc, schemaBadType, true, true));

        /* Build 3-program dependency chain: module 10 (prog 100) -> 20 (prog 200) -> 30 (prog 300) */
        DependencyGraph graph(alloc);
        ReloadDiagnostic diag{};
        const StringView symA[] = {StringView("core_rule")};
        const StringView symB[] = {StringView("ui_rule")};
        const StringView symC[] = {StringView("play_rule")};
        const ModuleId dep10[] = {10};
        const ModuleId dep20[] = {20};
        SUST03_CHECK(ctx, graph.AddModule(10, 100, StringView("res://core.das"), Span<const ModuleId>(),
                                          Span<const StringView>(symA, 1), Span<const StringView>(), &diag)
                              .IsOk());
        SUST03_CHECK(ctx, graph.AddModule(20, 200, StringView("res://ui.das"), Span<const ModuleId>(dep10, 1),
                                          Span<const StringView>(symB, 1), Span<const StringView>(symA, 1), &diag)
                              .IsOk());
        SUST03_CHECK(ctx, graph.AddModule(30, 300, StringView("res://play.das"), Span<const ModuleId>(dep20, 1),
                                          Span<const StringView>(symC, 1), Span<const StringView>(symB, 1), &diag)
                              .IsOk());

        /* ---- 4A: Fault-free E08 reference baseline (score 10 -> upgrade v2 -> click -> 30) ---- */
        {
            SustProgramCounters baseOld{};
            SustProgramCounters baseNew{};
            ReloadSession baseline(alloc);
            SUST03_CHECK(ctx, baseline.RegisterProgram(MakeTrackedProgram(alloc, 100, schemaV1, 10, &baseOld), &diag)
                                  .IsOk());
            auto hRes = baseline.CreateInstance(100, &diag);
            SUST03_CHECK(ctx, hRes.IsOk());
            if (hRes) {
                const InstanceHandle h = hRes.Value();
                SUST03_CHECK(ctx, baseline.BeginTick(&diag).IsOk());
                auto c1 = baseline.Call(h, kSustClickSig, 0, &diag);
                SUST03_CHECK(ctx, c1.IsOk() && c1.Value() == 10);
                SUST03_CHECK(ctx, baseline.EndTick(&diag).IsOk());

                SustFactoryContext fc{};
                fc.allocator = alloc;
                fc.Set(0, 100, &schemaV2, 20, &baseNew);
                ProgramFactory pf{&fc, &SustPrepareFn};
                const ProgramId p100[] = {100};
                SUST03_CHECK(ctx, baseline.PreparePrograms(Span<const ProgramId>(p100, 1), pf, &diag).IsOk());
                SUST03_CHECK(ctx, baseline.CommitPrepared(2, &diag).IsOk());
                SUST03_CHECK(ctx, baseline.BeginTick(&diag).IsOk());
                auto c2 = baseline.Call(h, kSustClickSig, 0, &diag);
                SUST03_CHECK(ctx, c2.IsOk() && c2.Value() == 30);
                SUST03_CHECK(ctx, CheckFieldInt(baseline.InstanceState(h), kSustComboField, 1));
                SUST03_CHECK(ctx, baseline.EndTick(&diag).IsOk());
            }
        }

        /* ---- 4B: REC-10 multi-program migration interruption -> old game continues -> retry publishes once ---- */
        SustProgramCounters v1C100{};
        SustProgramCounters v1C200{};
        SustProgramCounters v1C300{};
        SustProgramCounters v2C100{};
        SustProgramCounters v2C200{};
        SustProgramCounters v2C300{};
        ReloadSession session(alloc);
        SUST03_CHECK(ctx, session.RegisterProgram(MakeTrackedProgram(alloc, 100, schemaV1, 10, &v1C100), &diag).IsOk());
        SUST03_CHECK(ctx, session.RegisterProgram(MakeTrackedProgram(alloc, 200, schemaV1, 10, &v1C200), &diag).IsOk());
        SUST03_CHECK(ctx, session.RegisterProgram(MakeTrackedProgram(alloc, 300, schemaV1, 10, &v1C300), &diag).IsOk());

        auto h100R = session.CreateInstance(100, &diag);
        auto h200R = session.CreateInstance(200, &diag);
        auto h300R = session.CreateInstance(300, &diag);
        SUST03_CHECK(ctx, h100R.IsOk() && h200R.IsOk() && h300R.IsOk());
        if (!h100R || !h200R || !h300R) {
            return;
        }
        const InstanceHandle h100 = h100R.Value();
        const InstanceHandle h200 = h200R.Value();
        const InstanceHandle h300 = h300R.Value();

        auto sub100R = session.ConnectCallback(77u, h100, kSustSignalSig, &diag);
        auto sub300R = session.ConnectCallback(77u, h300, kSustSignalSig, &diag);
        SUST03_CHECK(ctx, sub100R.IsOk() && sub300R.IsOk());
        const uint64_t sub100Old = sub100R ? sub100R.Value() : 0u;
        const uint64_t sub300Old = sub300R ? sub300R.Value() : 0u;

        /* Tick 1 (v1 rules +10): establish old game state score=10, signal_count=1 */
        SUST03_CHECK(ctx, session.BeginTick(&diag).IsOk());
        SUST03_CHECK(ctx, session.Call(h100, kSustClickSig, 0, &diag).Value() == 10);
        SUST03_CHECK(ctx, session.Call(h200, kSustClickSig, 0, &diag).Value() == 10);
        SUST03_CHECK(ctx, session.Call(h300, kSustClickSig, 0, &diag).Value() == 10);
        auto d1 = session.DispatchCallback(77u, 1, &diag);
        SUST03_CHECK(ctx, d1.IsOk() && d1.Value() == 2u);
        SUST03_CHECK(ctx, session.EndTick(&diag).IsOk());
        SUST03_CHECK(ctx, session.CurrentTick() == 1u);

        const ModuleId changed10[] = {10};

        /* Fault 1: Mid-migration incompatible field type on 3rd program (100 & 200 already migrated in staging!) */
        {
            SustProgramCounters fail100{};
            SustProgramCounters fail200{};
            SustProgramCounters fail300{};
            SustFactoryContext fc{};
            fc.allocator = alloc;
            fc.Set(0, 100, &schemaV2, 20, &fail100);
            fc.Set(1, 200, &schemaV2, 20, &fail200);
            fc.Set(2, 300, &schemaBadType, 20, &fail300);
            ProgramFactory pf{&fc, &SustPrepareFn};

            ReloadDiagnostic failDiag{};
            auto res = session.PrepareFromClosure(graph, Span<const ModuleId>(changed10, 1), pf, &failDiag);
            SUST03_CHECK(ctx, res.IsErr());
            SUST03_CHECK(ctx, failDiag.error.code == ErrorCode::IncompatibleContent);
            SUST03_CHECK(ctx, failDiag.phase == ReloadPhase::Migration && failDiag.program == 300u &&
                                  failDiag.fieldId == kSustScoreField);
            SUST03_CHECK(ctx, session.PreparedProgramCount() == 0u);
            SUST03_CHECK(ctx, session.ProgramVersion(100) == 1u && session.ProgramVersion(200) == 1u &&
                                  session.ProgramVersion(300) == 1u);
            /* All 3 staged candidate programs MUST have been destroyed on rollback */
            SUST03_CHECK(ctx, fail100.destroyed == 1u && fail200.destroyed == 1u && fail300.destroyed == 1u);
            /* Zero pollution on live instances */
            SUST03_CHECK(ctx, CheckFieldInt(session.InstanceState(h100), kSustScoreField, 10) &&
                                  CheckFieldInt(session.InstanceState(h100), kSustLegacyField, 5) &&
                                  session.InstanceState(h100)->Find(kSustComboField) == nullptr);
            SUST03_CHECK(ctx, CheckFieldInt(session.InstanceState(h200), kSustScoreField, 10) &&
                                  CheckFieldInt(session.InstanceState(h300), kSustScoreField, 10));
            SUST03_CHECK(ctx, session.IsCallbackActive(sub100Old) && session.IsCallbackActive(sub300Old));
        }

        /* Fault 2: Mid-migration OOM interruption after 1st instance state is already migrated! */
        {
            SustProgramCounters oom100{};
            SustProgramCounters oom200{};
            SustProgramCounters oom300{};
            SustFactoryContext fc{};
            fc.allocator = alloc;
            fc.faultAlloc = &faultAlloc;
            fc.armOomOnProgram300 = true;
            fc.oomAfterAllocs = 2u; /* Allows staging array + 1st migrated StateInstance, fails on 2nd! */
            fc.Set(0, 100, &schemaV2, 20, &oom100);
            fc.Set(1, 200, &schemaV2, 20, &oom200);
            fc.Set(2, 300, &schemaV2, 20, &oom300);
            ProgramFactory pf{&fc, &SustPrepareFn};

            ReloadDiagnostic oomDiag{};
            auto res = session.PrepareFromClosure(graph, Span<const ModuleId>(changed10, 1), pf, &oomDiag);
            faultAlloc.Disarm();
            SUST03_CHECK(ctx, res.IsErr() && oomDiag.error.code == ErrorCode::OutOfMemory &&
                                  oomDiag.phase == ReloadPhase::Migration);
            SUST03_CHECK(ctx, faultAlloc.InjectedFailures() >= 1u);
            SUST03_CHECK(ctx, session.PreparedProgramCount() == 0u);
            SUST03_CHECK(ctx, session.ProgramVersion(100) == 1u && session.ProgramVersion(200) == 1u &&
                                  session.ProgramVersion(300) == 1u);
            SUST03_CHECK(ctx, oom100.destroyed == 1u && oom200.destroyed == 1u && oom300.destroyed == 1u);
            SUST03_CHECK(ctx, CheckFieldInt(session.InstanceState(h100), kSustScoreField, 10) &&
                                  CheckFieldInt(session.InstanceState(h200), kSustScoreField, 10) &&
                                  CheckFieldInt(session.InstanceState(h300), kSustScoreField, 10));
        }

        /* Old game session continues running normally after BOTH migration interruptions (10 -> 20)! */
        SUST03_CHECK(ctx, session.BeginTick(&diag).IsOk());
        SUST03_CHECK(ctx, session.Call(h100, kSustClickSig, 0, &diag).Value() == 20);
        SUST03_CHECK(ctx, session.Call(h200, kSustClickSig, 0, &diag).Value() == 20);
        SUST03_CHECK(ctx, session.Call(h300, kSustClickSig, 0, &diag).Value() == 20);
        auto d2 = session.DispatchCallback(77u, 1, &diag);
        SUST03_CHECK(ctx, d2.IsOk() && d2.Value() == 2u);
        SUST03_CHECK(ctx, session.EndTick(&diag).IsOk());
        SUST03_CHECK(ctx, session.CurrentTick() == 2u);
        SUST03_CHECK(ctx, CheckFieldInt(session.InstanceState(h100), kSustScoreField, 20) &&
                              CheckFieldInt(session.InstanceState(h100), kSustSignalField, 2));
        SUST03_CHECK(ctx, v1C100.clickCalls == 2u && v1C200.clickCalls == 2u && v1C300.clickCalls == 2u);

        /* Recovery: fix candidate scripts & retry -> verify publish-once & accurate migration */
        SustFactoryContext okFactory{};
        okFactory.allocator = alloc;
        okFactory.Set(0, 100, &schemaV2, 20, &v2C100);
        okFactory.Set(1, 200, &schemaV2, 20, &v2C200);
        okFactory.Set(2, 300, &schemaV2, 20, &v2C300);
        ProgramFactory okPf{&okFactory, &SustPrepareFn};

        SUST03_CHECK(ctx, session.PrepareFromClosure(graph, Span<const ModuleId>(changed10, 1), okPf, &diag).IsOk());
        SUST03_CHECK(ctx, session.PreparedProgramCount() == 3u);
        SUST03_CHECK(ctx, v2C100.bindCalls == 1u && v2C200.bindCalls == 1u && v2C300.bindCalls == 1u);

        /* Commit blocked while call is in-flight; succeeds once drained at tick boundary */
        CallLease lease;
        SUST03_CHECK(ctx, session.BeginCall(h100, lease, &diag).IsOk());
        SUST03_CHECK(ctx, session.CommitPrepared(3, &diag).Code() == ErrorCode::InvalidState);
        lease.End();
        SUST03_CHECK(ctx, session.CommitPrepared(3, &diag).IsOk());

        /* PUBLISH-ONCE GUARANTEE: repeating CommitPrepared MUST fail with NotFound and do nothing! */
        ReloadDiagnostic doubleCommitDiag{};
        SUST03_CHECK(ctx, session.CommitPrepared(4, &doubleCommitDiag).Code() == ErrorCode::NotFound);
        SUST03_CHECK(ctx, session.CurrentTick() == 3u);
        SUST03_CHECK(ctx, session.PreparedProgramCount() == 0u);
        SUST03_CHECK(ctx, session.ProgramVersion(100) == 2u && session.ProgramVersion(200) == 2u &&
                              session.ProgramVersion(300) == 2u);
        SUST03_CHECK(ctx, v1C100.destroyed == 1u && v1C200.destroyed == 1u && v1C300.destroyed == 1u);
        SUST03_CHECK(ctx, v2C100.bindCalls == 1u && v2C200.bindCalls == 1u && v2C300.bindCalls == 1u);

        /* Verify exact migrated state (post-failure score=20 preserved, combo=1 added, legacy dropped) */
        const MigrationStats& st = session.LastMigrationStats();
        SUST03_CHECK(ctx, st.preservedFields == 6u && st.addedFields == 3u && st.droppedFields == 3u);
        SUST03_CHECK(ctx, CheckFieldInt(session.InstanceState(h100), kSustScoreField, 20) &&
                              CheckFieldInt(session.InstanceState(h100), kSustSignalField, 2) &&
                              CheckFieldInt(session.InstanceState(h100), kSustComboField, 1) &&
                              session.InstanceState(h100)->Find(kSustLegacyField) == nullptr);
        SUST03_CHECK(ctx, CheckFieldInt(session.InstanceState(h200), kSustScoreField, 20) &&
                              CheckFieldInt(session.InstanceState(h300), kSustScoreField, 20));
        /* Old callbacks revoked; new callbacks routed to v2 only */
        SUST03_CHECK(ctx, !session.IsCallbackActive(sub100Old) && !session.IsCallbackActive(sub300Old));
        SUST03_CHECK(ctx, session.RevokedCallbackCount() == 2u && session.ActiveCallbackCount() == 2u);

        /* Tick 4 under v2 rules (+20): score 20 -> 40, signal_count 2 -> 3, 0 ghost calls on v1 */
        SUST03_CHECK(ctx, session.BeginTick(&diag).IsOk());
        SUST03_CHECK(ctx, session.Call(h100, kSustClickSig, 0, &diag).Value() == 40);
        SUST03_CHECK(ctx, session.Call(h200, kSustClickSig, 0, &diag).Value() == 40);
        SUST03_CHECK(ctx, session.Call(h300, kSustClickSig, 0, &diag).Value() == 40);
        auto d3 = session.DispatchCallback(77u, 1, &diag);
        SUST03_CHECK(ctx, d3.IsOk() && d3.Value() == 2u);
        SUST03_CHECK(ctx, session.EndTick(&diag).IsOk());
        SUST03_CHECK(ctx, v1C100.clickCalls == 2u && v1C100.signalCalls == 2u);
        SUST03_CHECK(ctx, v2C100.clickCalls == 1u && v2C100.signalCalls == 1u && v2C300.signalCalls == 1u);
        SUST03_CHECK(ctx, CheckFieldInt(session.InstanceState(h100), kSustScoreField, 40) &&
                              CheckFieldInt(session.InstanceState(h100), kSustSignalField, 3));
    }

    /* Full teardown leak verification via custom tracking allocator */
    SUST03_CHECK(ctx, faultAlloc.ActiveCount() == 0u && faultAlloc.ActiveBytes() == 0u &&
                          faultAlloc.InvalidDeallocs() == 0u && faultAlloc.CrossContextDeallocs() == 0u);
    printf("SUST03_CASE04 rec10_type_fail=ROLLED_BACK rec10_oom_fail=ROLLED_BACK old_continue=20 "
           "publish_once=2,2,2 v2_score=40 leaks=%llu\n",
           static_cast<unsigned long long>(faultAlloc.ActiveCount()));
}

void ResolvePluginDir(int argc, char** argv, char* outDir, size_t outCap) noexcept {
    outDir[0] = '\0';
    for (int i = 1; i + 1 < argc; ++i) {
        if (strcmp(argv[i], "--plugin-dir") == 0) {
            snprintf(outDir, outCap, "%s", argv[i + 1]);
            return;
        }
    }
    if (argc > 0 && argv[0] != nullptr) {
        const char* lastSlash = strrchr(argv[0], '/');
        const char* lastBack = strrchr(argv[0], '\\');
        const char* sep = lastSlash > lastBack ? lastSlash : lastBack;
        if (sep != nullptr) {
            const size_t len = static_cast<size_t>(sep - argv[0]);
            if (len < outCap) {
                memcpy(outDir, argv[0], len);
                outDir[len] = '\0';
            }
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    char pluginDir[512]{};
    ResolvePluginDir(argc, argv, pluginDir, sizeof(pluginDir));

    TestContext ctx;
    printf("NOVA_SUST03_TESTS start\n");
    printf("SUST03_RUNTIME plugin_mode=wasm_static ptr=%u\n", static_cast<unsigned>(sizeof(void*)));

    ctx.BeginCase("SUST03-01 dynamic plugin load/execute/unload/reload v1->v2 and churn (0 leaks)");
    Case01DynamicPluginLifecycleAndReload(ctx, pluginDir);
    CheckLiveReplacement(ctx, true);
    CheckLiveReplacement(ctx, false);
    if (ctx.caseFailures == 0u) {
        printf("SUST03_C21 identity_rejected=4 last_restore_rejected=1 old_score=20 new_score=30 swaps=1 leaks=0\n");
    }
    ctx.EndCase();

    ctx.BeginCase("SUST03-02 ABI mismatch, short struct rejection and REC-06 partial-init rollback/re-register");
    Case02AbiRejectionAndRec06Recovery(ctx, pluginDir);
    ctx.EndCase();

    ctx.BeginCase("SUST03-03 compatibility matrix (Reflection ClassDB, Interpreter/AOT profiles, asset binary headers)");
    Case03CompatibilityMatrix(ctx);
    ctx.EndCase();

    ctx.BeginCase("SUST03-04 REC-10 multi-program hot-reload migration interruption, old continuation & publish-once");
    Case04Rec10MigrationInterruptionAndRecovery(ctx);
    ctx.EndCase();

    printf("NOVA_SUST03_TESTS summary cases=%llu checks=%llu failures=%llu failed_cases=%llu\n",
           static_cast<unsigned long long>(ctx.cases), static_cast<unsigned long long>(ctx.checks),
           static_cast<unsigned long long>(ctx.failures), static_cast<unsigned long long>(ctx.failedCases));
    if (ctx.failures == 0) {
        printf("NOVA_SUST03_TESTS PASS\n");
        return 0;
    }
    printf("NOVA_SUST03_TESTS FAIL\n");
    return 1;
}
