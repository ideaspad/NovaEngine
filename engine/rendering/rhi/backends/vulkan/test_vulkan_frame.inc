// Regression for a HUD upload followed by game and UI submissions.
constexpr bool TestFrameSubmissions() {
    const auto offscreen = FrameSync(false, 0, false);
    const auto upload = FrameSync(true, 0, false);
    const auto retry = FrameSync(true, 0, false); // no publication on queue failure
    const auto game = FrameSync(true, 1, false);
    const auto ui = FrameSync(true, 2, false);
    const auto finish = FrameSync(true, 3, true);
    const auto next = FrameSync(true, 0, false);
    return !offscreen.waitAcquire && !offscreen.signalReady && upload.waitAcquire && !upload.signalReady &&
           retry.waitAcquire && !retry.signalReady && !game.waitAcquire && !game.signalReady &&
           !ui.waitAcquire && !ui.signalReady && !finish.waitAcquire && finish.signalReady &&
           next.waitAcquire && !next.signalReady;
}
static_assert(TestFrameSubmissions());
// Reacquired HUD target: the first logical barrier can be color -> color.
static_assert(RestoreAcquired(ResourceLayout::Present, ResourceLayout::ColorAttachment));
static_assert(!RestoreAcquired(ResourceLayout::Undefined, ResourceLayout::ColorAttachment));
static_assert(!RestoreAcquired(ResourceLayout::Present, ResourceLayout::Undefined));
static_assert(!RestoreAcquired(ResourceLayout::Present, ResourceLayout::Present));
static_assert(!RestoreAcquired(ResourceLayout::ColorAttachment, ResourceLayout::ColorAttachment));
