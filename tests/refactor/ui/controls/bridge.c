#include <nova/ui_controls.h>
#include <nova/ui_layout.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

static unsigned checks;

#define CHECK(test)                                                                                                    \
    do {                                                                                                               \
        if (!(test)) {                                                                                                 \
            fprintf(stderr, "bridge.c:%d: %s\n", __LINE__, #test);                                                     \
            return 1;                                                                                                  \
        }                                                                                                              \
        ++checks;                                                                                                      \
    } while (0)

static NovaUiNode Node(uint64_t id, uint32_t kind, float x, float width, float height) {
    NovaUiNode node = {0};
    node.rootGuid = UINT64_C(0xc300000000000024);
    node.instance = 1;
    node.generation = 1;
    node.localId = id;
    node.parent = NOVA_UI_NONE;
    node.kind = kind;
    node.enabled = 1;
    node.x = x;
    node.width = width;
    node.height = height;
    node.maxWidth = 16777216;
    node.maxHeight = 16777216;
    node.opacity = 1;
    if (kind == NOVA_UI_BUTTON || kind == NOVA_UI_TEXT_INPUT) {
        node.input = NOVA_UI_RECEIVE;
    }
    if (kind == NOVA_UI_BUTTON) {
        node.action = UINT64_C(0xfe00000000000000) + id;
        node.signature = NOVA_UI_INVOKE;
    }
    return node;
}

static uint32_t Show(NovaUiLayout* layout, const NovaUiNode* nodes, uint32_t count, uint64_t version) {
    NovaUiRequest request = {0};
    request.nodes = nodes;
    request.count = count;
    request.nodeBytes = count * (uint32_t)sizeof(*nodes);
    request.frame = version;
    request.version = version;
    request.bindingGeneration = 1;
    request.target = 1;
    request.targetGeneration = 1;
    request.width = 640;
    request.height = 320;
    request.scale = 1;
    request.language.data = "zh-CN";
    request.language.size = 5;
    const uint32_t status = nova_ui_prepare(layout, &request);
    if (status != NOVA_UI_OK) {
        return status;
    }
    const NovaUiReceipt receipt = {version, version, 1, 1, version, 1};
    return nova_ui_present(layout, &receipt);
}

static uint32_t Batch(NovaUiLayout* layout, const NovaUiControlEvent* events, NovaUiControlResult* results,
                      uint32_t count) {
    return nova_ui_controls_batch(layout, NOVA_UI_CONTROLS_ABI, events, count * (uint32_t)sizeof(*events), results,
                                  count * (uint32_t)sizeof(*results), count);
}

static uint32_t Read(NovaUiLayout* layout, uint32_t row, NovaUiControlState* state) {
    return nova_ui_controls_read(layout, NOVA_UI_CONTROLS_ABI, row, state, sizeof(*state), NULL, 0, NULL, 0);
}

static int BatchLimits(NovaUiLayout* layout, uint64_t action) {
    // Keep the full-sized buffers off the stack. A failed batch must leave
    // both its outputs and the outstanding pointer capture available for retry.
    static NovaUiControlEvent events[NOVA_UI_MAX_EVENTS + 1];
    static NovaUiControlResult results[NOVA_UI_MAX_EVENTS + 1];
    events[0].kind = NOVA_UI_PRESS;
    events[0].x = 20;
    events[0].y = 10;
    CHECK(Batch(layout, events, results, 1) == NOVA_UI_OK && results[0].hit.row == 0);
    events[0].kind = NOVA_UI_RELEASE;
    for (uint32_t i = 1; i <= NOVA_UI_MAX_EVENTS; ++i) {
        events[i].kind = NOVA_UI_CANCEL;
    }
    const uint32_t last = NOVA_UI_MAX_EVENTS - 1;
    results[0].status = results[last].status = 999;
    CHECK(Batch(layout, events, results, NOVA_UI_MAX_EVENTS + 1) == NOVA_UI_CAPACITY);
    CHECK(Batch(layout, events, (NovaUiControlResult*)(void*)events, 1) == NOVA_UI_INVALID_ARGUMENT);
    events[last].text.data = (const char*)results;
    events[last].text.size = 1;
    CHECK(Batch(layout, events, results, NOVA_UI_MAX_EVENTS) == NOVA_UI_INVALID_ARGUMENT);
    CHECK(results[0].status == 999 && results[last].status == 999);
    events[last].text.data = NULL;
    events[last].text.size = 0;
    CHECK(Batch(layout, events, results, NOVA_UI_MAX_EVENTS) == NOVA_UI_OK);
    CHECK(results[0].status == NOVA_UI_OK && results[0].hit.action == action);
    CHECK(results[1].status == NOVA_UI_STALE && results[last].status == NOVA_UI_STALE);
    return 0;
}

static int PointerEvents(NovaUiLayout* layout, uint64_t action) {
    NovaUiControlEvent events[3] = {{0}};
    NovaUiControlResult results[3] = {{0}};
    events[0].kind = NOVA_UI_PRESS;
    events[0].pointer = 63;
    events[0].x = 20;
    events[0].y = 10;
    events[1] = events[0];
    events[1].kind = NOVA_UI_RELEASE;
    CHECK(Batch(layout, NULL, NULL, 0) == NOVA_UI_OK);
    CHECK(nova_ui_controls_batch(layout, 0, NULL, 0, NULL, 0, 0) == NOVA_UI_INCOMPATIBLE_ABI);
    CHECK(nova_ui_controls_batch(layout, NOVA_UI_CONTROLS_ABI, events, sizeof(*events) - 1, results, sizeof(*results),
                                 1) == NOVA_UI_INCOMPATIBLE_ABI);
    CHECK(nova_ui_controls_batch(layout, NOVA_UI_CONTROLS_ABI, events, sizeof(*events), results, sizeof(*results) - 1,
                                 1) == NOVA_UI_INCOMPATIBLE_ABI);
    CHECK(Batch(layout, NULL, NULL, UINT32_MAX) == NOVA_UI_CAPACITY);
    CHECK(Batch(layout, NULL, results, 1) == NOVA_UI_INVALID_ARGUMENT);

    // The last malformed command must not consume an earlier valid release.
    CHECK(Batch(layout, events, results, 1) == NOVA_UI_OK && results[0].hit.action == 0);
    results[0].status = 999;
    events[2].kind = NOVA_UI_KEY;
    events[2].key = UINT32_MAX;
    CHECK(Batch(layout, events + 1, results, 2) == NOVA_UI_INVALID_ARGUMENT && results[0].status == 999);
    events[2].kind = NOVA_UI_RELEASE;
    events[2].pointer = 64;
    CHECK(Batch(layout, events + 1, results, 2) == NOVA_UI_INVALID_ARGUMENT);
    events[2].pointer = 0;
    events[2].x = NAN;
    CHECK(Batch(layout, events + 1, results, 2) == NOVA_UI_INVALID_ARGUMENT);
    events[2] = events[1];
    CHECK(Batch(layout, events + 1, results, 2) == NOVA_UI_OK);
    CHECK(results[0].status == NOVA_UI_OK && results[0].hit.action == action && results[0].hit.row == 0);
    CHECK(results[1].hit.action == 0);
    events[1].kind = NOVA_UI_BLUR;
    CHECK(Batch(layout, events, results, 3) == NOVA_UI_OK && results[2].hit.action == 0);
    CHECK(nova_ui_focus(layout, 0) == NOVA_UI_OK);
    events[0].kind = NOVA_UI_KEY;
    events[0].key = NOVA_UI_KEY_ENTER;
    CHECK(Batch(layout, events, results, 1) == NOVA_UI_OK && results[0].hit.action == action);
    return 0;
}

static int EditEvents(NovaUiLayout* layout) {
    NovaUiControlEvent events[2] = {{0}};
    NovaUiControlResult results[2] = {{0}};
    NovaUiControlState state = {0};
    char text[4] = "???";
    char preedit[4] = "???";
    const uint32_t abi = NOVA_UI_CONTROLS_ABI;
    CHECK(nova_ui_focus(layout, 1) == NOVA_UI_OK);
    CHECK(Read(layout, NOVA_UI_NONE, &state) == NOVA_UI_OK);
    CHECK(state.keyboardToken != 0 && state.requested == 1 && state.keyboardRow == 1 && state.area.width > 0);
    CHECK(nova_ui_controls_read(layout, abi, 1, &state, sizeof(state) - 1, NULL, 0, NULL, 0) ==
          NOVA_UI_INCOMPATIBLE_ABI);
    CHECK(Read(layout, 500, &state) == NOVA_UI_INVALID_ARGUMENT);
    events[0].kind = NOVA_UI_COMMIT;
    events[0].token = state.keyboardToken;
    events[0].text.data = "领";
    events[0].text.size = 3;
    events[1] = events[0];
    CHECK(Batch(layout, events, results, 2) == NOVA_UI_OK);
    CHECK(results[0].status == NOVA_UI_OK && results[1].status == NOVA_UI_STALE);
    CHECK(Read(layout, NOVA_UI_NONE, &state) == NOVA_UI_OK && state.keyboardToken != events[0].token);
    events[0].token = state.keyboardToken;
    events[0].kind = NOVA_UI_COMPOSITION;
    events[0].text.data = "取";
    CHECK(Batch(layout, events, results, 1) == NOVA_UI_OK && results[0].status == NOVA_UI_OK);
    CHECK(nova_ui_controls_read(layout, abi, 1, &state, sizeof(state), text, 3, preedit, 2) == NOVA_UI_CAPACITY);
    CHECK(state.textSize == 3 && state.preeditSize == 3 && text[0] == '?' && preedit[0] == '?');
    CHECK(nova_ui_controls_read(layout, abi, 1, &state, sizeof(state), text, 3, text, 3) == NOVA_UI_INVALID_ARGUMENT);
    CHECK(nova_ui_controls_read(layout, abi, 1, &state, sizeof(state), text, 3, preedit, 3) == NOVA_UI_OK);
    CHECK(memcmp(text, "领", 3) == 0 && memcmp(preedit, "取", 3) == 0);
    events[0].kind = NOVA_UI_CANCEL;
    events[0].text.data = NULL;
    events[0].text.size = 0;
    CHECK(Batch(layout, events, results, 1) == NOVA_UI_OK && results[0].status == NOVA_UI_OK);
    CHECK(Read(layout, 1, &state) == NOVA_UI_CAPACITY && state.textSize == 3 && state.preeditSize == 0);
    CHECK(nova_ui_invalidate(layout) == NOVA_UI_OK);
    CHECK(Read(layout, NOVA_UI_NONE, &state) == NOVA_UI_OK && state.requested == 0);
    return 0;
}

static int Reuse(NovaUiLayout* layout, NovaUiNode* nodes) {
    NovaUiControlEvent events[2] = {{0}};
    NovaUiControlResult results[2] = {{0}};
    NovaUiControlState state = {0};
    events[0].kind = NOVA_UI_REQUEST_IMAGE;
    events[0].row = 3;
    events[1].kind = NOVA_UI_PRESS;
    events[1].x = 330;
    events[1].y = 16;
    CHECK(Batch(layout, events, results, 2) == NOVA_UI_OK);
    CHECK(results[0].status == NOVA_UI_OK && results[0].token != 0 && results[0].imageKey == nodes[3].payload);
    CHECK(results[0].row == 3 && results[1].hit.row == 3 && results[1].hit.action == 0);
    CHECK(Read(layout, 3, &state) == NOVA_UI_OK && state.imageState == NOVA_UI_IMAGE_PENDING);
    events[0].kind = NOVA_UI_RESOLVE_IMAGE;
    events[0].token = results[0].token;
    events[0].imageKey = results[0].imageKey;
    events[0].resource = 97;
    events[1].kind = NOVA_UI_RELEASE;
    ++nodes[3].payload;
    ++nodes[3].generation;
    CHECK(Show(layout, nodes, 5, 2) == NOVA_UI_OK);
    CHECK(Batch(layout, events, results, 2) == NOVA_UI_OK);
    CHECK(results[0].status == NOVA_UI_STALE && results[1].hit.action == 0);
    CHECK(Read(layout, 3, &state) == NOVA_UI_OK && state.resource == 0 && state.imageKey == nodes[3].payload);
    NovaUiControlEvent request = {0};
    request.kind = NOVA_UI_REQUEST_IMAGE;
    request.row = 3;
    CHECK(Batch(layout, &request, results, 1) == NOVA_UI_OK && results[0].status == NOVA_UI_OK);
    events[0].token = results[0].token;
    events[0].imageKey = results[0].imageKey;
    events[1].kind = NOVA_UI_SCROLL_TO;
    events[1].row = 2;
    events[1].offset = 32;
    CHECK(Batch(layout, events, results, 2) == NOVA_UI_OK);
    CHECK(results[0].status == NOVA_UI_OK && results[1].status == NOVA_UI_OK);
    CHECK(Read(layout, 3, &state) == NOVA_UI_OK && state.resource == 97 && state.imageState == NOVA_UI_IMAGE_READY);
    NovaUiHit hit = {0};
    CHECK(nova_ui_hit_test(layout, 330, 16, &hit) == NOVA_UI_OK && hit.row == 3);
    CHECK(Show(layout, nodes, 5, 3) == NOVA_UI_OK);
    CHECK(Read(layout, 2, &state) == NOVA_UI_OK && state.offset == 32);
    CHECK(nova_ui_hit_test(layout, 330, 16, &hit) == NOVA_UI_OK && hit.row == 4);
    events[0] = events[1];
    events[0].kind = NOVA_UI_PRESS;
    events[1].kind = NOVA_UI_RELEASE;
    CHECK(Batch(layout, events, results, 2) == NOVA_UI_OK && results[1].hit.action == nodes[4].action);
    return 0;
}

int main(void) {
    NovaUiLayout* layout = NULL;
    CHECK(nova_ui_create(NOVA_UI_ABI, sizeof(NovaUiRequest), sizeof(NovaUiNode), sizeof(NovaUiRow), &layout) ==
          NOVA_UI_OK);
    NovaUiNode nodes[5];
    nodes[0] = Node(1, NOVA_UI_BUTTON, 0, 80, 32);
    nodes[1] = Node(2, NOVA_UI_TEXT_INPUT, 100, 120, 32);
    nodes[2] = Node(3, NOVA_UI_LIST, 300, 80, 32);
    nodes[2].clip = 1;
    nodes[2].flow = NOVA_UI_COLUMN;
    nodes[3] = Node(4, NOVA_UI_BUTTON, 0, 80, 32);
    nodes[3].parent = 2;
    nodes[3].payload = UINT64_C(0xf100000000000001);
    nodes[4] = Node(5, NOVA_UI_BUTTON, 0, 80, 32);
    nodes[4].parent = 2;
    nodes[4].payload = UINT64_C(0xf100000000000003);
    CHECK(Show(layout, nodes, 5, 1) == NOVA_UI_OK);
    CHECK(BatchLimits(layout, nodes[0].action) == 0);
    CHECK(PointerEvents(layout, nodes[0].action) == 0);
    CHECK(Reuse(layout, nodes) == 0);
    CHECK(EditEvents(layout) == 0);
    CHECK(nova_ui_destroy(layout) == NOVA_UI_OK);
    printf("{\"abi\":%u,\"checks\":%u,\"status\":\"pass\"}\n", (unsigned)NOVA_UI_CONTROLS_ABI, checks);
    return 0;
}
