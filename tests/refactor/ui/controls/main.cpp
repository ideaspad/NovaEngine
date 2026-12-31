#include "cases.hpp"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

namespace {
namespace ui = nova::ui::layout;
using fixture::Node;
using fixture::Panel;
using ui::KeyCode;
using ui::Kind;
using ui::Status;

void Require(bool ready, const char* stage) {
    if (!ready) {
        fprintf(stderr, "Missing prerequisite for %s\n", stage);
        exit(EXIT_FAILURE);
    }
}

void Show(Panel& panel, uint32_t count) {
    Require(panel.Prepare(count) == Status::Ok, "prepare");
    Require(panel.Present() == Status::Ok, "present");
}

void Result(const char* label, Status status) {
    printf("[\"status\",\"%s\",%u]\n", label, static_cast<uint32_t>(status));
}

void Event(const char* label, ui::Hit hit) {
    printf("[\"event\",\"%s\",%u,%u,%" PRIu64 "]\n", label, static_cast<uint32_t>(hit.input), hit.row, hit.action);
}

void Focus(const char* label, const Panel& panel) {
    printf("[\"focus\",\"%s\",%u]\n", label, panel.service.Focused());
}

void Hex(ui::Utf8 text) {
    Require(text.size == 0 || text.data, "UTF-8 view");
    for (uint32_t i = 0; i < text.size; ++i) {
        printf("%02x", static_cast<unsigned int>(static_cast<unsigned char>(text.data[i])));
    }
}

void Edit(const char* label, const Panel& panel, uint32_t row) {
    const ui::EditView view = panel.controls.Edit(row);
    const ui::KeyboardState keyboard = panel.controls.Keyboard();
    printf("[\"edit\",\"%s\",%u,%d,\"", label, panel.service.Focused(), keyboard.requested);
    Hex(view.text);
    printf("\",\"");
    Hex(view.preedit);
    printf("\"]\n");
}

void Text() {
    Panel panel;
    ui::Controls& controls = panel.controls;
    panel.scale = 1.5f;
    panel.safe = {12, 18, 16, 20};
    panel.nodes[0] = Node(ui::kNone, 1, Kind::Panel, 0, 0, 320, 200);
    panel.nodes[1] = Node(0, 2, Kind::TextInput, 10, 8, 140, 32);
    panel.nodes[1].text = {"奖", 3};
    panel.nodes[2] = Node(0, 3, Kind::Button, 160, 8, 90, 32, 1017);
    Show(panel, 3);
    Result("text focus", controls.Focus(1));
    const ui::KeyboardState first = controls.Keyboard();
    printf("[\"keyboard\",%d,%u,%.9g,%.9g,%.9g,%.9g]\n", first.token != 0, first.row, first.area.x, first.area.y,
           first.area.width, first.area.height);
    Result("compose", controls.Composition(first.token, {"励", 3}));
    Edit("composing", panel, 1);
    Result("truncated input", controls.Composition(first.token, {"励", 2}));
    Edit("preedit retained", panel, 1);
    panel.nodes[1].local.mask = ui::kColor;
    panel.nodes[1].local.color = 0x123456ff;
    Show(panel, 3);
    Edit("restyled", panel, 1);
    Result("cancel", controls.Cancel(first.token));
    Edit("cancelled", panel, 1);
    Result("after cancel", controls.Commit(first.token, {"旧", 3}));
    const uint64_t second = controls.Keyboard().token;
    Result("compose again", controls.Composition(second, {"li", 2}));
    Result("commit", controls.Commit(second, {"励", 3}));
    Result("replay commit", controls.Commit(second, {"励", 3}));
    Show(panel, 3);
    Edit("committed", panel, 1);
    const uint64_t third = controls.Keyboard().token;
    Result("before focus change", controls.Composition(third, {"待", 3}));
    Result("switch", controls.Focus(2));
    Edit("unfocused", panel, 1);
    Result("late commit", controls.Commit(third, {"迟", 3}));
    Require(controls.Focus(1) == Status::Ok, "return to edit");
    const uint64_t fourth = controls.Keyboard().token;
    Result("before blur", controls.Composition(fourth, {"选", 3}));
    controls.Blur();
    Edit("blurred", panel, 1);
    Result("late composition", controls.Composition(fourth, {"迟", 3}));
    Require(controls.Focus(1) == Status::Ok, "edit after blur");
    (void)controls.Key(KeyCode::Backspace);
    Edit("backspace", panel, 1);
}

void Modal() {
    Panel panel;
    ui::Controls& controls = panel.controls;
    panel.nodes[0] = Node(ui::kNone, 1, Kind::Button, 0, 0, 320, 200, 1017);
    panel.nodes[1] = Node(ui::kNone, 2, Kind::Layer, 100, 50, 180, 120, 1099);
    panel.nodes[1].input = ui::Input::Block;
    panel.nodes[2] = Node(1, 3, Kind::TextInput, 8, 8, 120, 30);
    panel.nodes[3] = Node(1, 4, Kind::Button, 8, 50, 120, 30, 1050);
    Show(panel, 1);
    Require(controls.Focus(0) == Status::Ok, "prior focus");
    Event("before modal", controls.Press(7, 20, 20));
    Show(panel, 4);
    Focus("modal entry", panel);
    Event("outside modal", controls.HitTest(20, 20));
    Event("covered capture", controls.Release(7, 20, 20));
    Result("behind modal", controls.Focus(0));
    (void)controls.Key(KeyCode::Next);
    Focus("next", panel);
    Event("enter", controls.Key(KeyCode::Enter));
    (void)controls.Key(KeyCode::Next);
    Focus("wrap", panel);
    (void)controls.Key(KeyCode::Previous);
    Focus("previous", panel);
    Require(controls.Focus(2) == Status::Ok, "modal input");
    const uint64_t token = controls.Keyboard().token;
    Result("modal composition", controls.Composition(token, {"拼", 3}));
    Event("escape edit", controls.Key(KeyCode::Escape));
    Edit("modal cancelled", panel, 2);
    Result("late modal text", controls.Commit(token, {"迟", 3}));
    Event("escape panel", controls.Key(KeyCode::Escape));
    Event("press on top", controls.Press(8, 120, 110));
    Show(panel, 1);
    Focus("restored", panel);
    Event("release after close", controls.Release(8, 120, 110));
    Event("press after close", controls.Press(9, 120, 110));
    Event("release once", controls.Release(9, 120, 110));
    Event("repeat release", controls.Release(9, 120, 110));
}

void Capture() {
    Panel panel;
    ui::Controls& controls = panel.controls;
    panel.nodes[0] = Node(ui::kNone, 1, Kind::Button, 0, 0, 120, 40, 1016);
    panel.nodes[1] = Node(ui::kNone, 2, Kind::Button, 0, 0, 120, 40, 1017);
    Show(panel, 2);
    Event("down", controls.Press(1, 10, 10));
    Event("outside", controls.Release(1, 120, 10));
    Event("down before blur", controls.Press(2, 10, 10));
    controls.Blur();
    Event("release after blur", controls.Release(2, 10, 10));
    Event("down before disable", controls.Press(3, 10, 10));
    panel.nodes[1].enabled = false;
    Show(panel, 2);
    Event("release on disabled", controls.Release(3, 10, 10));
    Event("disabled hit", controls.HitTest(10, 10));
    Event("disabled press", controls.Press(4, 10, 10));
    Event("disabled release", controls.Release(4, 10, 10));
    panel.nodes[1].enabled = true;
    Show(panel, 2);
    Event("before revoke", controls.Press(5, 10, 10));
    controls.Invalidate();
    ++panel.binding;
    Show(panel, 2);
    Event("release after rebind", controls.Release(5, 10, 10));
    Event("before generation", controls.Press(6, 10, 10));
    ++panel.nodes[1].source.generation;
    Show(panel, 2);
    Event("release after generation", controls.Release(6, 10, 10));
    Event("before action", controls.Press(7, 10, 10));
    panel.nodes[1].action = 2017;
    Show(panel, 2);
    Event("release after action", controls.Release(7, 10, 10));
    Event("new press", controls.Press(8, 10, 10));
    Event("new release", controls.Release(8, 10, 10));
}

void FocusChanges() {
    Panel panel;
    ui::Controls& controls = panel.controls;
    panel.nodes[0] = Node(ui::kNone, 1, Kind::Button, 0, 0, 120, 40, 1017);
    panel.nodes[1] = Node(ui::kNone, 2, Kind::Button, 140, 0, 120, 40, 1018);
    Show(panel, 2);
    Event("press before focus", controls.Press(1, 20, 20));
    Result("move focus", controls.Focus(1));
    Focus("programmatic", panel);
    Event("release after focus", controls.Release(1, 20, 20));
    Event("press before navigation", controls.Press(2, 20, 20));
    Event("navigate", controls.Key(KeyCode::Next));
    Focus("keyboard", panel);
    Event("release after navigation", controls.Release(2, 20, 20));

    // Keyboard focus follows the most recent pointer. The two captures
    // still belong to their respective presses until release.
    Event("pointer one", controls.Press(3, 20, 20));
    Event("pointer two", controls.Press(4, 160, 20));
    Focus("two pointers", panel);
    Event("unrelated release", controls.Release(5, 20, 20));
    Event("first pointer up", controls.Release(3, 20, 20));
    Event("second pointer up", controls.Release(4, 160, 20));
}

void Scroll() {
    Panel panel;
    ui::Controls& controls = panel.controls;
    panel.nodes[0] = Node(ui::kNone, 1, Kind::Scroll, 20, 20, 100, 40);
    panel.nodes[1] = Node(0, 2, Kind::Button, 0, 0, 100, 40, 11);
    panel.nodes[2] = Node(0, 3, Kind::Button, 0, 40, 100, 40, 12);
    Show(panel, 3);
    Result("negative offset", controls.ScrollTo(0, -1));
    Event("outside scroller", controls.HitTest(30, 60));
    Event("before scroll", controls.Press(10, 30, 30));
    Result("request scroll", controls.ScrollTo(0, 40));
    Require(panel.Prepare(3) == Status::Ok, "scroll candidate");
    Event("pending scroll", controls.HitTest(30, 30));
    const float pending = controls.Offset(0);
    Result("failed scroll", panel.Present(false));
    const float failed = controls.Offset(0);
    Event("after failed scroll", controls.HitTest(30, 30));
    Require(controls.ScrollTo(0, 40) == Status::Ok, "retry scroll");
    Show(panel, 3);
    printf("[\"offsets\",%.9g,%.9g,%.9g]\n", pending, failed, controls.Offset(0));
    Event("scrolled", controls.HitTest(30, 30));
    Event("release after scroll", controls.Release(10, 30, 30));
}

void Image(const char* label, const Panel& panel) {
    const ui::ImageView view = panel.controls.Image(1);
    printf("[\"image\",\"%s\",%" PRIu64 ",%u,%" PRIu64 ",%" PRIu64 "]\n", label, view.key,
           static_cast<uint32_t>(view.state), view.resource, view.generation);
}

void List() {
    Panel panel;
    ui::Controls& controls = panel.controls;
    fixture::BindWindow(panel, 0);
    Show(panel, 6);
    Event("list clip", controls.HitTest(20, 72));
    Event("first press", controls.Press(10, 20, 20));
    ui::ImageTicket old{};
    Result("request A", controls.RequestImage(1, old));
    Image("A pending", panel);
    constexpr uint32_t kIndex = 3000;
    fixture::BindWindow(panel, kIndex);
    const uint64_t key = panel.nodes[1].payload;
    panel.nodes[1].payload = 0;
    Result("empty key", panel.Prepare(6));
    panel.nodes[1].payload = panel.nodes[2].payload;
    Result("duplicate key", panel.Prepare(6));
    panel.nodes[1].payload = key;
    Result("jump", controls.ScrollTo(0, kIndex * fixture::kStride));
    Require(panel.Prepare(6) == Status::Ok, "list candidate");
    Image("B pending presentation", panel);
    Result("list failure", panel.Present(false));
    Image("A retained", panel);
    Require(controls.ScrollTo(0, kIndex * fixture::kStride) == Status::Ok, "second jump");
    Show(panel, 6);
    printf("[\"window\",%u,%.9g]\n", panel.service.Shown().count, controls.Offset(0));
    Image("B empty", panel);
    Event("B under pointer", controls.HitTest(20, 20));
    Event("release after recycle", controls.Release(10, 20, 20));
    Result("late A", controls.ResolveImage(old, 41));
    Image("B after late A", panel);

    ui::ImageTicket first{};
    Result("request B", controls.RequestImage(1, first));
    Result("load failed", controls.ResolveImage(first, 0));
    Image("B failed", panel);
    ui::ImageTicket second{};
    Result("retry B", controls.RequestImage(1, second));
    Result("late failed request", controls.ResolveImage(first, 42));
    Image("B retrying", panel);
    Result("resolved B", controls.ResolveImage(second, 43));
    Result("duplicate B", controls.ResolveImage(second, 99));
    Image("B ready", panel);
    Event("press B", controls.Press(11, 20, 20));
    Event("release B", controls.Release(11, 20, 20));
    Event("duplicate release B", controls.Release(11, 20, 20));

    fixture::BindWindow(panel, 0);
    Require(controls.ScrollTo(0, 0) == Status::Ok, "return to A");
    Show(panel, 6);
    ui::ImageTicket current{};
    Result("request A again", controls.RequestImage(1, current));
    Result("stale A after return", controls.ResolveImage(old, 44));
    Result("stale B after return", controls.ResolveImage(second, 45));
    Image("A recycled", panel);
    Result("resolved new A", controls.ResolveImage(current, 46));
    Image("A ready", panel);
}

// The OS may drop the old up on blur. A fresh down must immediately
// establish its own capture even when it reuses the same pointer ID.
void MissingRelease() {
    Panel panel;
    ui::Controls& controls = panel.controls;
    panel.nodes[0] = Node(ui::kNone, 1, Kind::Button, 0, 0, 200, 40, 1001);
    Show(panel, 1);
    Event("old down", controls.Press(0, 10, 10));
    controls.Blur();
    Show(panel, 1);
    Event("first fresh down", controls.Press(0, 10, 10));
    Event("first fresh up", controls.Release(0, 10, 10));
    Event("next down", controls.Press(0, 10, 10));
    Event("next up", controls.Release(0, 10, 10));
}

void Layers(Panel& panel) {
    panel.nodes[0] = Node(ui::kNone, 1, Kind::Button, 0, 0, 200, 40, 1001);
    panel.nodes[1] = Node(ui::kNone, 2, Kind::Layer, 0, 0, 200, 120, 1002);
    panel.nodes[1].input = ui::Input::Block;
    panel.nodes[2] = Node(1, 3, Kind::TextInput, 0, 0, 200, 40);
    panel.nodes[3] = Node(ui::kNone, 4, Kind::Layer, 0, 0, 200, 120, 1003);
    panel.nodes[3].input = ui::Input::Block;
    panel.nodes[4] = Node(3, 5, Kind::Button, 0, 0, 200, 40, 1004);
}

void ModalBlur() {
    Panel panel;
    Layers(panel);
    ui::Controls& controls = panel.controls;
    Show(panel, 3);
    Edit("initial modal edit", panel, 2);
    const uint64_t token = controls.Keyboard().token;
    Require(controls.Composition(token, {"拼", 3}) == Status::Ok, "modal preedit");
    controls.Blur();
    Edit("modal blur", panel, 2);
    Show(panel, 3);
    Edit("modal repaint", panel, 2);
    Show(panel, 3);
    Edit("modal repaint again", panel, 2);
    Result("late modal commit", controls.Commit(token, {"迟", 3}));
    Result("explicit modal focus", controls.Focus(2));
    Edit("modal focus returned", panel, 2);
    controls.Blur();
    Show(panel, 3);
    Event("resume by tab", controls.Key(KeyCode::Next));
    Edit("modal tab returned", panel, 2);
    controls.Blur();
    Show(panel, 3);
    Event("resume by click", controls.Press(0, 10, 10));
    Event("modal edit up", controls.Release(0, 10, 10));
    Edit("modal click returned", panel, 2);
}

void RemoveMiddle() {
    Panel panel;
    Layers(panel);
    Show(panel, 1);
    Require(panel.controls.Focus(0) == Status::Ok, "base focus");
    Show(panel, 3);
    Focus("middle", panel);
    Show(panel, 5);
    Focus("top", panel);
    // Remove only the middle layer. The surviving top moves from row 3 to 1.
    panel.nodes[1] = panel.nodes[3];
    panel.nodes[2] = panel.nodes[4];
    panel.nodes[2].parent = 1;
    Show(panel, 3);
    Focus("after removing middle", panel);
    Event("surviving top", panel.controls.Key(KeyCode::Enter));
    Show(panel, 1);
    Focus("skip removed layer", panel);
    Event("base restored", panel.controls.Key(KeyCode::Enter));
}

void BlurDuringPrepare() {
    Panel panel;
    Layers(panel);
    Show(panel, 3);
    Edit("before pending blur", panel, 2);
    panel.nodes[2].x = 30;
    Require(panel.Prepare(3) == Status::Ok, "candidate before blur");
    panel.controls.Blur();
    Result("late display after blur", panel.Present());
    printf("[\"shown after blur\",%" PRIu64 "]\n", panel.service.Shown().version);
    Edit("after stale display", panel, 2);
    Show(panel, 3);
    Edit("after replacement", panel, 2);
    Result("recover focus", panel.controls.Focus(2));
    Edit("after explicit focus", panel, 2);
}
} // namespace

int main() {
    Text();
    Modal();
    Capture();
    FocusChanges();
    Scroll();
    List();
    MissingRelease();
    ModalBlur();
    RemoveMiddle();
    BlurDuringPrepare();
    return fflush(stdout) == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
