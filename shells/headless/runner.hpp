#pragma once
#include <kernel.hpp>
namespace nova::headless {
// Test service counting control events and shutdown hooks.
class EventCounterPlugin final : public IPlugin {
public:
    explicit EventCounterPlugin(StringName event) : m_event(event) {}
    StringView Name() const override {
        return "EventCounter";
    }
    Result<void> Build(PluginContext& ctx) override;
    void Shutdown(PluginContext&) override {
        ++shutdowns;
    }
    unsigned events = 0;
    unsigned shutdowns = 0;

private:
    StringName m_event;
};
template <class T, class... Args> Unique<IPlugin> Own(Args&&... args) {
    T* object = new (std::nothrow) T(std::forward<Args>(args)...);
    return {object, [](IPlugin* plugin, void*) noexcept { delete plugin; }, nullptr};
}
struct Record {
    uint64_t tick = 0;
    uint32_t input = 0;
    uint32_t state = 0;
    bool operator==(const Record&) const = default;
};
[[nodiscard]] Result<void> Replay(Span<const uint32_t> inputs, Span<Record> records, bool cancel = false);
} // namespace nova::headless
