#include "cases.hpp"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

namespace {
namespace ui = nova::ui::layout;
using ui::Service;
using ui::Status;

// Only guard prerequisites for further sampling. oracle.py checks the
// observed records against the independent geometry and transition table.
void Require(bool ready, const char* operation) {
    if (!ready) {
        fprintf(stderr, "Cannot sample layout after %s\n", operation);
        exit(EXIT_FAILURE);
    }
}

void State(const char* label, const Service& service, Status status) {
    const ui::Snapshot& shown = service.Shown();
    printf("[\"state\",\"%s\",%u,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%u]\n", label,
           static_cast<uint32_t>(status), service.Candidate().version, shown.version, shown.submission,
           shown.bindingGeneration, service.Focused());
}

void Show(Service& service, const ui::Request& request) {
    const Status prepared = service.Prepare(request);
    if (prepared != Status::Ok) {
        State("prepare failed", service, prepared);
    }
    Require(prepared == Status::Ok, "prepare");
    Require(service.Present(fixture::Receipt(request)) == Status::Ok, "present");
}

void Hit(const char* label, const Service& service, float x, float y) {
    const ui::Hit hit = service.HitTest(x, y);
    printf("[\"hit\",\"%s\",%.9g,%.9g,%u,%u,%" PRIu64 "]\n", label, x, y, static_cast<uint32_t>(hit.input), hit.row,
           hit.action);
}

const ui::Row& Row(const ui::Snapshot& snapshot, uint32_t index) {
    Require(snapshot.rows && index < snapshot.count, "missing row");
    return snapshot.rows[index];
}

void Box(const char* label, const ui::Row& row) {
    const ui::Transform& t = row.transform;
    const ui::Rect& b = row.bounds;
    printf("[\"box\",\"%s\",%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g]\n", label, t.m00, t.m01, t.m02, t.m10,
           t.m11, t.m12, b.x, b.y, b.width, b.height);
}

void Presentation() {
    Service service;
    fixture::Cards cards;
    Hit("empty", service, 720, 270);
    Show(service, cards.Request(1));
    State("focus", service, service.Focus(2));
    Box("left", Row(service.Shown(), 1));
    Box("narrow", Row(service.Shown(), 2));
    Hit("narrow inside", service, 739.5f, 270);
    Hit("narrow edge", service, 740, 270);
    Hit("narrow 100", service, 760, 270);

    cards.nodes[2].width = 120;
    const ui::Request next = cards.Request(2);
    State("candidate", service, service.Prepare(next));
    Box("pending", Row(service.Candidate(), 2));
    Hit("pending", service, 760, 270);
    ui::Receipt stale = fixture::Receipt(next);
    ++stale.targetGeneration;
    State("foreign target", service, service.Present(stale));
    stale = fixture::Receipt(next);
    --stale.frame;
    State("wrong frame", service, service.Present(stale));
    State("not presented", service, service.Present(fixture::Receipt(next, false)));
    Hit("failed 100", service, 760, 270);
    Hit("failed inside", service, 720, 270);
    State("late success", service, service.Present(fixture::Receipt(next)));
    State("reuse version", service, service.Prepare(next));

    const ui::Request retry = cards.Request(3);
    Require(service.Prepare(retry) == Status::Ok, "retry");
    // Mutate caller storage while the prepared snapshot is pending.
    cards.right[0] = 77;
    cards.nodes[2].width = 5;
    cards.nodes[2].action = 999;
    ui::Receipt reused = fixture::Receipt(retry);
    reused.submission = fixture::Receipt(next).submission;
    State("reuse submission", service, service.Present(reused));
    State("retry", service, service.Present(fixture::Receipt(retry)));
    const ui::Row& right = Row(service.Shown(), 2);
    Box("wide", right);
    const ui::Source& source = right.source;
    Require(source.placements && source.placementCount == 2, "placement");
    printf("[\"source\",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 "]\n",
           source.rootGuid, source.instance, source.generation, source.localId, source.component, source.placements[0],
           source.placements[1]);
    Hit("wide origin", service, 660, 238);
    Hit("wide 100", service, 760, 270);
    Hit("wide 120", service, 780, 270);
    Hit("wide bottom", service, 720, 302);
    Hit("sibling", service, 240, 270);
}

void Rebinding() {
    Service service;
    fixture::Cards cards;
    Show(service, cards.Request(1));
    Require(service.Focus(2) == Status::Ok, "focus");
    const ui::Request revision = cards.Request(2);
    cards.nodes[2].signature = ui::ActionSignature::None;
    State("bad signature", service, service.Prepare(revision));
    Hit("prior action", service, 720, 270);
    cards.nodes[2].signature = ui::ActionSignature::Invoke;
    const ui::Node first = cards.nodes[1];
    cards.nodes[1] = cards.nodes[2];
    cards.nodes[2] = first;
    Require(service.Prepare(revision) == Status::Ok, "reorder");
    State("focus follows source", service, service.Present(fixture::Receipt(revision)));
    Hit("reordered", service, 720, 270);
    cards.nodes[1].action = 2017;
    const ui::Request changed = cards.Request(3);
    Require(service.Prepare(changed) == Status::Ok, "action change");
    State("new action", service, service.Present(fixture::Receipt(changed)));
    Hit("new action", service, 720, 270);
    Require(service.Focus(1) == Status::Ok, "refocus");
    const ui::Request pending = cards.Request(4);
    Require(service.Prepare(pending) == Status::Ok, "before invalidation");
    service.Invalidate();
    State("revoked candidate", service, service.Present(fixture::Receipt(pending)));
    Hit("revoked", service, 720, 270);
    ui::Request fresh = cards.Request(5);
    State("old binding", service, service.Prepare(fresh));
    fresh.bindingGeneration = 2;
    cards.nodes[1].source.generation++;
    Require(service.Prepare(fresh) == Status::Ok, "new binding");
    State("binding restored", service, service.Present(fixture::Receipt(fresh)));
    Hit("restored", service, 720, 270);
}

void Layers() {
    Service service;
    fixture::Cards cards;
    Show(service, cards.Request(1, 4));
    Hit("pass", service, 720, 270);
    cards.nodes[3].input = ui::Input::Block;
    Show(service, cards.Request(2, 4));
    Hit("block", service, 720, 270);
    cards.nodes[3].input = ui::Input::Receive;
    cards.nodes[3].kind = ui::Kind::Button;
    cards.nodes[3].signature = ui::ActionSignature::Invoke;
    cards.nodes[3].action = 303;
    Show(service, cards.Request(3, 4));
    Hit("front", service, 720, 270);
    cards.nodes[3].enabled = false;
    Show(service, cards.Request(4, 4));
    Hit("disabled front", service, 720, 270);
    State("disabled focus", service, service.Focus(3));
    cards.nodes[0].enabled = false;
    Show(service, cards.Request(5));
    Hit("disabled parent", service, 720, 270);
}

void SafeArea() {
    Service service;
    ui::Node nodes[]{fixture::Node(1, ui::kNone, 200, 150), fixture::Node(2, 0, 100, 100),
                     fixture::Button(120, 64, fixture::kClaimRight)};
    nodes[0].clip = true;
    nodes[1].clip = true;
    nodes[1].x = 30;
    nodes[1].y = 20;
    nodes[2].parent = 1;
    nodes[2].x = 20;
    nodes[2].y = 10;
    nodes[2].minWidth = 120;
    Show(service, fixture::View(nodes, 3, 1));
    Hit("unscaled", service, 60, 40);
    ui::Request resized = fixture::View(nodes, 3, 2);
    resized.width = 320;
    resized.height = 200;
    resized.safe = {16, 12, 24, 20};
    resized.scale = 2;
    Show(service, resized);
    const ui::Row& button = Row(service.Shown(), 2);
    Box("scaled", button);
    const ui::Rect& c = button.clip;
    printf("[\"clip\",%.9g,%.9g,%.9g,%.9g]\n", c.x, c.y, c.width, c.height);
    Hit("old point", service, 60, 40);
    Hit("scaled origin", service, 116, 72);
    Hit("inside clip", service, 275.5f, 179.5f);
    Hit("nested clip", service, 276, 100);
    Hit("safe bottom", service, 140, 180);
    resized.safe.right = 100;
    ++resized.frame;
    ++resized.version;
    Show(service, resized);
    Hit("safe inside", service, 219.5f, 100);
    Hit("safe right", service, 220, 100);
}

void Typography() {
    Service service;
    ui::Node nodes[]{fixture::Node(1, ui::kNone, ui::kAuto, ui::kAuto), fixture::Node(2, 0, ui::kAuto, ui::kAuto),
                     fixture::Button(8, 24, fixture::kClaimRight)};
    nodes[0].flow = ui::Flow::Column;
    nodes[0].local.mask = ui::kPadding | ui::kGap;
    nodes[0].local.padding = 3;
    nodes[0].local.gap = 4;
    char title[] = "领取";
    nodes[1].kind = ui::Kind::Text;
    nodes[1].text = {title, 6};
    nodes[1].local.mask = ui::kColor | ui::kMotion;
    nodes[1].local.color = 0xff4433ff;
    nodes[1].local.motionMs = 125;
    nodes[1].instance.mask = ui::kColor;
    nodes[1].instance.color = 0;
    nodes[2].minWidth = 36;
    nodes[2].maxHeight = 14;

    ui::Request request = fixture::View(nodes, 3, 1);
    request.measure = fixture::Measure;
    request.theme.mask = ui::kColor | ui::kFontSize | ui::kWeight | ui::kFamily | ui::kMotion;
    request.theme.family = {"Test", 4};
    request.theme.fontSize = 12;
    request.theme.weight = 600;
    request.theme.motionMs = 80;
    Show(service, request);
    Box("small column", Row(service.Shown(), 0));
    Box("small button", Row(service.Shown(), 2));
    printf("[\"theme before\",%u]\n", Row(service.Shown(), 2).style.color);
    Hit("small", service, 12, 20);
    Require(service.Focus(2) == Status::Ok, "text focus");
    request.version = 2;
    request.frame = 102;
    request.theme.fontSize = 24;
    request.theme.color = 0x112233ff;
    request.language = {"en-US", 5};
    State("measure failed", service, service.Prepare(request));
    Hit("preserved", service, 12, 20);
    request.language = {"zh-CN", 5};
    Require(service.Prepare(request) == Status::Ok, "language retry");
    title[0] = '!';
    State("larger font", service, service.Present(fixture::Receipt(request)));
    const ui::Row& text = Row(service.Shown(), 1);
    Box("large column", Row(service.Shown(), 0));
    Box("large text", text);
    Box("large button", Row(service.Shown(), 2));
    printf("[\"theme after\",%u]\n", Row(service.Shown(), 2).style.color);
    const bool copied = text.text.size == 6 && text.text.data && memcmp(text.text.data, "领取", 6) == 0;
    printf("[\"text\",%d,%u,%u,%u,%u,%.9g,%.9g,%.9g,%.9g,%.9g,%u,%u]\n", copied, text.themeMask, text.localMask,
           text.instanceMask, text.style.color, text.style.fontSize, text.style.motionMs, text.metrics.width,
           text.metrics.height, text.metrics.baseline, text.metrics.lines, text.metrics.fallbacks);
    Hit("before reflow", service, 12, 20);
    Hit("after reflow", service, 12, 32);
    request.version = 3;
    request.frame = 103;
    request.scale = 1.5f;
    nodes[1].text = {"领取", 6};
    Show(service, request);
    Box("scaled column", Row(service.Shown(), 0));
    Box("scaled button", Row(service.Shown(), 2));
    const ui::TextMetrics& metrics = Row(service.Shown(), 1).metrics;
    printf("[\"scaled metrics\",%.9g,%.9g]\n", metrics.width, metrics.height);
    Hit("fractional", service, 58, 48);
    Hit("fractional edge", service, 58.5f, 48);
}

void BadInputs() {
    Service service;
    fixture::Cards cards;
    Show(service, cards.Request(1));
    Require(service.Focus(2) == Status::Ok, "focus before errors");
    ui::Request test = cards.Request(2, 4);
    test.scale = 0;
    State("scale", service, service.Prepare(test));
    test.scale = 1;
    test.safe.left = 961;
    State("insets", service, service.Prepare(test));
    test.safe.left = 0;
    cards.nodes[3].parent = 3;
    State("self parent", service, service.Prepare(test));
    cards.nodes[3].parent = 0;
    const ui::Source original = cards.nodes[3].source;
    cards.nodes[3].source = cards.nodes[2].source;
    State("duplicate", service, service.Prepare(test));
    cards.nodes[3].source = original;
    cards.nodes[3].payload = 0;
    State("missing effect", service, service.Prepare(test));
    cards.nodes[3].payload = 27;
    cards.nodes[3].minWidth = 50;
    cards.nodes[3].maxWidth = 49;
    State("min max", service, service.Prepare(test));
    cards.nodes[3].maxWidth = 120;
    cards.nodes[2].action = 0;
    State("missing action", service, service.Prepare(test));
    cards.nodes[2].action = fixture::kClaimRight;
    uint64_t path[ui::kMaxPlacements + 1]{};
    for (uint32_t i = 0; i <= ui::kMaxPlacements; ++i) {
        path[i] = i + 1;
    }
    cards.nodes[3].source.placements = path;
    cards.nodes[3].source.placementCount = ui::kMaxPlacements + 1;
    State("path overflow", service, service.Prepare(test));
    cards.nodes[3].source.placementCount = ui::kMaxPlacements;
    cards.nodes[0].flow = ui::Flow::Row;
    cards.nodes[0].local.mask = ui::kGap;
    cards.nodes[0].local.gap = 8;
    cards.nodes[1].x = 0;
    cards.nodes[1].y = 0;
    cards.nodes[2].x = 0;
    cards.nodes[2].y = 0;
    cards.nodes[2].vertical = ui::Align::Center;
    Show(service, test);
    const ui::Source& source = Row(service.Shown(), 3).source;
    Require(source.placementCount == ui::kMaxPlacements && source.placements, "full path");
    printf("[\"full path\",%u,%" PRIu64 "]\n", source.placementCount, source.placements[source.placementCount - 1]);
    Box("row", Row(service.Shown(), 2));
    Hit("row gap", service, 124, 270);
    Hit("row start", service, 128, 270);
    State("clear focus", service, service.Focus(ui::kNone));
}
} // namespace

int main() {
    Presentation();
    Rebinding();
    Layers();
    SafeArea();
    Typography();
    BadInputs();
    return fflush(stdout) == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
