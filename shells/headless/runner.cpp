#include "runner.hpp"

namespace nova::headless {
namespace {
class Simulation final : public IPlugin {
public:
    Simulation(Span<const uint32_t> inputs, Span<Record> records, bool cancel)
        : m_inputs(inputs), m_records(records), m_cancel(cancel) {}
    StringView Name() const override {
        return "Simulation";
    }
    Span<const StringView> Dependencies() const override {
        return {m_deps, 1};
    }
    Result<void> Build(PluginContext& ctx) override {
        m_service = ctx.Services().Find<EventCounterPlugin>();
        if (!m_service) {
            return Error{ErrorCode::MissingDependency, "Shell", "EventCounter"};
        }
        const Result<void> result = ctx.RegisterStageSystem(Stage::FixedUpdate, "Step", {Step, this});
        if (m_cancel) {
            ctx.CancelStartup();
        }
        return result;
    }

private:
    static void Step(void* state, float) {
        Simulation& self = *static_cast<Simulation*>(state);
        const unsigned i = self.m_cursor++;
        const uint32_t input = self.m_inputs[i];
        self.m_state = self.m_state * 33u + input + self.m_service->events;
        self.m_records[i] = {i + uint64_t{1}, input, self.m_state};
    }
    const StringView m_deps[1] = {"EventCounter"};
    Span<const uint32_t> m_inputs;
    Span<Record> m_records;
    bool m_cancel;
    EventCounterPlugin* m_service = nullptr;
    unsigned m_cursor = 0;
    uint32_t m_state = 0;
};
} // namespace
Result<void> EventCounterPlugin::Build(PluginContext& ctx) {
    Result<void> registered = ctx.Services().Register(this, ctx.Scope());
    if (!registered) {
        return registered;
    }
    return ctx.SubscribeControlEvent(
        m_event, {[](void* target, Span<const uint8_t>) { ++static_cast<EventCounterPlugin*>(target)->events; }, this});
}
Result<void> Replay(Span<const uint32_t> inputs, Span<Record> records, bool cancel) {
    if (inputs.Size() > UINT32_MAX || inputs.Size() > records.Size()) {
        return Error{ErrorCode::BufferTooSmall, "Shell", "records"};
    }
    pal::HeadlessHost host;
    StringInternTable names(host.heap.Context());
    StringName event;
    if (!names.TryIntern("Pulse", event)) {
        return Error{ErrorCode::OutOfMemory, "Shell", "event"};
    }
    Unique<EngineApp> instance =
        MakeUnique<EngineApp>(host.heap.Context(), EngineConfig{.headless = true, .workers = 2});
    if (!instance) {
        return Error{ErrorCode::OutOfMemory, "Shell", "app"};
    }
    EngineApp& app = *instance;
    Result<void> result = app.Inject(host.Services());
    if (result) {
        result = app.AddPlugin(Own<Simulation>(inputs, records, cancel));
    }
    if (result) {
        result = app.AddPlugin(Own<EventCounterPlugin>(event));
    }
    if (result) {
        result = app.Initialize();
    }
    if (result) {
        app.Emit(event);
        for (size_t i = 0; i < inputs.Size() && result; ++i) {
            result = app.StepFixedTicks(1);
            if (result && (app.CurrentTick() != records[i].tick || app.CommittedTick() != records[i].tick)) {
                return Error{ErrorCode::InvalidState, "Shell", "tick"};
            }
        }
    }
    app.Shutdown();
    if (!app.Stopped() || app.Services() || app.Effects()) {
        return Error{ErrorCode::InternalError, "Shell", "residue"};
    }
    return result;
}
} // namespace nova::headless
