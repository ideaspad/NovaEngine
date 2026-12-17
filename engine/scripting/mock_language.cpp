#include "mock_language.hpp"

namespace nova::script {
namespace {
MockLanguage* g_active = nullptr;
class MockContext final : public ScriptContext {
public:
    MockContext(const ScriptAsset& asset, uint64_t version, WorldKey key, const NovaLanguageTableV1& table, void* scratch)
        : ScriptContext(asset, version, key), m_table(table), m_scratch(scratch) {}
    ~MockContext() override { m_table.destroy(m_scratch, m_table.user_data); }

    Result<int32_t> Invoke(HostState host, ScriptStateBlock& state, int32_t delta, ScriptDiagnostic&) noexcept override {
        if (world != host.owner.world || !host.Resolve()) {
            return Fail(ErrorCode::InvalidHandle, "mock owner");
        }
        const int index = state.Index(7);
        if (index < 0) {
            return Fail(ErrorCode::InvalidArgument, "missing score");
        }
        NovaValue value{};
        value.kind = NOVA_VALUE_KIND_INT64;
        value.int_value = state.fields[index].value;
        if (m_table.call(m_scratch, m_table.user_data, "reset", 5, nullptr, 0, nullptr) != NOVA_EXT_OK ||
            m_table.set(m_scratch, m_table.user_data, "score", 5, &value) != NOVA_EXT_OK) {
            return Fail(ErrorCode::InvalidState, "mock property");
        }
        value.int_value = delta;
        NovaValue output{};
        if (m_table.call(m_scratch, m_table.user_data, "add_score", 9, &value, 1, &output) != NOVA_EXT_OK ||
            output.kind != NOVA_VALUE_KIND_INT64) {
            return Fail(ErrorCode::InvalidState, "mock invocation");
        }
        if (output.int_value < INT32_MIN || output.int_value > INT32_MAX) {
            return Fail(ErrorCode::Overflow, "score");
        }
        state.fields[index].value = static_cast<int32_t>(output.int_value);
        return state.fields[index].value;
    }

private:
    const NovaLanguageTableV1& m_table;
    void* m_scratch;
};
} // namespace

Result<void> MockLanguage::Initialize() noexcept {
    if (g_active) {
        return Fail(ErrorCode::AlreadyExists, "mock extension active");
    }
    NovaExtensionHost_Init(&m_host);
    NovaExtensionInitInfo info{};
    NovaExtensionHost_FillInitInfo(&m_host, NovaExtensionHost_IssueToken(&m_host, &m_token), &info);
    if (NovaExtensionHost_InvokeEntry(&m_host, &info, nova_mock_extension_entry) == NOVA_EXT_OK) {
        m_table = NovaExtensionHost_FindLanguage(&m_host, Name().Data(), static_cast<uint32_t>(Name().Size()));
    }
    if (!m_table) {
        NovaExtensionHost_RevokeToken(&m_host, &m_token);
        return Fail(ErrorCode::InvalidState, "C99 registration");
    }
    g_active = this;
    return {};
}
MockLanguage::~MockLanguage() {
    if (m_table) {
        NovaExtensionHost_UnregisterLanguage(&m_host, Name().Data(), static_cast<uint32_t>(Name().Size()));
        NovaExtensionHost_RevokeToken(&m_host, &m_token);
        g_active = nullptr;
    }
}
Result<ScriptContext*> MockLanguage::Prepare(const ScriptAsset& asset, uint64_t version, WorldKey world,
                                            ScriptDiagnostic&) noexcept {
    if (!m_table || !asset.source.IsEmpty() || asset.path != "res://score.mock" ||
        !asset.defaults.Validate() || asset.defaults.count != 1 || asset.defaults.fields[0].id != 7 ||
        asset.defaults.fields[0].kind != Kind::Int32) {
        return Fail(ErrorCode::IncompatibleContent, "expected static mock score program");
    }
    void* scratch = m_table->create(m_table->user_data);
    if (scratch) {
        auto* context = new (std::nothrow) MockContext(asset, version, world, *m_table, scratch);
        if (context) {
            return context;
        }
        m_table->destroy(scratch, m_table->user_data);
    }
    return Fail(ErrorCode::OutOfMemory, "mock context");
}
} // namespace nova::script
