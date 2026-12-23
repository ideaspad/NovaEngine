#include "text_input.hpp"
#include <stdio.h>

using namespace nova;
using namespace nova::ios_host;

struct Input {
    uint64_t focus = 1;
    uint32_t marks = 0, commits = 0, feeds = 0, cancels = 0;
    ErrorCode code = ErrorCode::Ok;
    StringView accepted{};

    uint64_t TextInputGeneration() const noexcept { return focus; }
    Result<void> Take(StringView value) noexcept {
        if (code != ErrorCode::Ok) return Error{code, "test", "rejected"};
        accepted = value;
        return {};
    }
    Result<void> ImeSetComposition(StringView value) noexcept { ++marks; return Take(value); }
    Result<void> ImeCommitComposition(StringView value) noexcept { ++commits; return Take(value); }
    Result<void> FeedTextInput(StringView value) noexcept { ++feeds; return Take(value); }
    Result<void> ImeCancelComposition() noexcept { ++cancels; return {}; }
};

#define CHECK(expr) do { if (!(expr)) { printf("failed at %d: %s\n", __LINE__, #expr); return 1; } } while (0)

int main() {
    Input app;
    TextInputLease edit{1};
    const auto apply = [&](StringView text, bool marked = false, bool retry = false) {
        return edit.Apply(app, text, marked, retry).action;
    };
    CHECK(apply("ni", true) == NativeEdit::Marked && edit.composing);
    app.code = ErrorCode::OutOfCapacity;
    CHECK(apply("你好") == NativeEdit::Correct && edit.composing && edit.correcting);
    CHECK(app.commits == 1 && !app.feeds && !app.cancels && app.accepted == StringView("ni"));
    app.code = ErrorCode::Ok;
    CHECK(apply("你") == NativeEdit::Correct && app.commits == 1);
    CHECK(apply("你", false, true) == NativeEdit::Accepted && !edit.composing && !edit.correcting);
    CHECK(app.commits == 2 && !app.feeds && app.accepted == StringView("你"));

    app.code = ErrorCode::OutOfCapacity;
    CHECK(apply("zh", true) == NativeEdit::Correct && edit.composing);
    CHECK(apply("zh", true, true) == NativeEdit::Correct && app.marks == 2);
    app.code = ErrorCode::Ok;
    CHECK(apply("中", false, true) == NativeEdit::Accepted && app.commits == 3 && !app.feeds);
    CHECK(apply("a", true) == NativeEdit::Marked);
    CHECK(apply("") == NativeEdit::Accepted && app.cancels == 1 && !edit.composing);
    CHECK(apply(StringView("x\0z", 3)) == NativeEdit::Correct && !app.feeds);
    CHECK(apply("abc", false, true) == NativeEdit::Accepted && app.feeds == 1);

    app.code = ErrorCode::OutOfCapacity;
    CHECK(apply("too long") == NativeEdit::Correct && app.feeds == 2);
    app.focus = 2;
    CHECK(apply("x", false, true) == NativeEdit::Retire && !edit.generation && app.feeds == 2);
    app.code = ErrorCode::Ok;
    edit = {2};
    CHECK(apply("x", true) == NativeEdit::Marked);
    app.focus = 3;
    CHECK(apply("y", true) == NativeEdit::Retire && app.marks == 4);
    edit.Cancel(app);
    CHECK(app.cancels == 1);

    edit = {3};
    CHECK(apply("z", true) == NativeEdit::Marked);
    app.code = ErrorCode::StaleLease;
    CHECK(apply("字") == NativeEdit::Retire && !edit.generation && app.commits == 4 && app.feeds == 2);
    CHECK(apply("字", false, true) == NativeEdit::Retire && app.commits == 4 && app.feeds == 2);
    app.code = ErrorCode::Ok;
    edit = {3};
    CHECK(apply("x", true) == NativeEdit::Marked);
    edit.Cancel(app);
    CHECK(app.cancels == 2 && !edit.generation);

    const auto caret = NativeCaret(true, 120, 75, 60, 3, 320, 640);
    CHECK(caret.x == 40 && caret.y == 25 && caret.height == 20);
    const auto clipped = NativeCaret(true, 1000, 1280, 48, 2, 320, 640);
    CHECK(clipped.x == 319 && clipped.y == 616 && clipped.height == 24);
    CHECK(NativeCaret(false, 120, 75, 60, 3, 320, 640).x == 0);
    CHECK(NativeCaret(true, 120, NAN, 60, 3, 320, 640).height == 1);
    CHECK(NativeCaret(true, 120, 75, 60, 0, 320, 640).height == 1);
    printf("iOS text focus generation, explicit retry, discard and caret contracts PASS\n");
    return 0;
}
