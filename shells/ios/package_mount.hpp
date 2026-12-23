#pragma once
#include "sequence/error.hpp"

namespace nova::ios_host {

// Borrowed only by the synchronous InitializeWithPackage call. Binding must
// precede catalog registration so ForceGpu can validate its live consumer.
template <class App, class Bind>
struct InitialMount {
    App& owner;
    Bind& bind;
    bool (*ready)(App&) noexcept;
    Error (*packageError)() noexcept;
    bool attempted = false;

    [[nodiscard]] Error Failure(StringView stage) const noexcept {
        const auto error = packageError();
        return error.IsOk() ? Error{ErrorCode::InvalidState, "iOS.Package", stage} : error;
    }

    [[nodiscard]] static Result<void> Apply(void* context, App& app) noexcept {
        auto* mount = static_cast<InitialMount*>(context);
        if (!mount || mount->attempted || &app != &mount->owner || !app.IsInitialized()) {
            return Error{ErrorCode::InvalidState, "iOS.Package", "invalid mount boundary"};
        }
        mount->attempted = true;
        auto bound = mount->bind();
        if (!bound) return bound.GetError();
        if (!mount->ready(app)) return mount->Failure("native package registration failed");
        return {};
    }
};

} // namespace nova::ios_host
