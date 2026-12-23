#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "../windows_ime.hpp"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { printf("IME check failed at %d: %s\n", __LINE__, #expr); return 1; } } while (0)

int main(int argc, char** argv) {
    using nova::ErrorCode;
    using nova::windows::ImeCaret;
    using nova::windows::ImeSession;
    using Action = ImeSession::Action;
    ImeSession session{};
    CHECK(session.Accept(10));
    CHECK(session.Resolve(ErrorCode::OutOfCapacity) == Action::Retry);
    CHECK(session.Accept(10));
    CHECK(session.Resolve(ErrorCode::Ok) == Action::Continue);
    CHECK(session.Resolve(ErrorCode::OutOfCapacity) == Action::Retry);
    CHECK(!session.Accept(11));
    CHECK(session.canceled && !session.owner);
    CHECK(!session.Accept(10));
    session.Start(12);
    CHECK(session.Accept(12));
    CHECK(session.Resolve(ErrorCode::StaleLease) == Action::Cancel);
    CHECK(!session.Accept(12));
    session.Start(13);
    CHECK(!session.Accept(0));
    session.Start(0);
    CHECK(!session.Accept(14));
    session.Start(15);
    CHECK(session.Resolve(ErrorCode::InvalidState) == Action::Report);
    CHECK(session.Resolve(ErrorCode::InvalidArgument) == Action::Report);
    CHECK(session.Resolve(ErrorCode::OutOfMemory) == Action::Report);
    CHECK(session.Resolve(ErrorCode::DeviceLost) == Action::Report);
    session.Cancel();
    CHECK(!session.Accept(15));

    ImeCaret caret{};
    CHECK(caret.Set(3.5f, 7.5f, 23.0f, 640, 400));
    CHECK(caret.left == 3 && caret.top == 7 && caret.bottom == 30);
    CHECK(caret.Set(-30, -5, 10, 640, 400));
    CHECK(caret.left == 0 && caret.top == 0 && caret.bottom == 5);
    CHECK(caret.Set(640, 400, 15, 640, 400));
    CHECK(caret.left == 639 && caret.top == 399 && caret.bottom == 400);
    CHECK(caret.Set(FLT_MAX, FLT_MAX, FLT_MAX, 1, 1));
    CHECK(caret.left == 0 && caret.top == 0 && caret.bottom == 1);
    CHECK(!caret.Set(0, 0, 10, 0, 1));
    CHECK(!caret.Set(0, 0, 0, 1, 1));
    CHECK(!caret.Set(NAN, 0, 10, 1, 1));
    CHECK(!caret.Set(0, INFINITY, 10, 1, 1));
    printf("Win32 IME generation, rejection and caret checks passed\n");
    if (argc > 1) {
        CHECK(argc == 2 && !strcmp(argv[1], "--private-context"));
        // IMM32 needs an associated HWND. Never show or activate this window.
        CHECK(caret.Set(88.5f, 17, 26, 640, 400));
        const HWND window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"Nova IME test",
                                            WS_POPUP, 0, 0, 320, 180, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        CHECK(window && !IsWindowVisible(window));
        const HIMC context = ImmCreateContext();
        CHECK(context);
        const HIMC previous = ImmAssociateContext(window, context);
        COMPOSITIONFORM composition{};
        CANDIDATEFORM candidate{};
        const bool positioned = nova::windows::PositionIme(context, caret);
        const BOOL gotComposition = ImmGetCompositionWindow(context, &composition);
        const BOOL gotCandidate = ImmGetCandidateWindow(context, 0u, &candidate);
        const HIMC restored = ImmAssociateContext(window, previous);
        CHECK(DestroyWindow(window));
        CHECK(ImmDestroyContext(context));
        CHECK(restored == context);
        CHECK(positioned && gotComposition && gotCandidate);
        CHECK(composition.dwStyle == CFS_POINT && composition.ptCurrentPos.x == 88 &&
              composition.ptCurrentPos.y == 17);
        CHECK(candidate.dwStyle == CFS_EXCLUDE && candidate.ptCurrentPos.x == 88 &&
              candidate.ptCurrentPos.y == 43);
        CHECK(candidate.rcArea.left == 88 && candidate.rcArea.right == 89 &&
              candidate.rcArea.top == 17 && candidate.rcArea.bottom == 43);
        printf("Private IMM32 composition and candidate positions verified\n");
    }
    return 0;
}
