#include "trace_internal.hpp"

#include <string.h>

namespace nova::trace::detail {
namespace {
constexpr uint32_t kEnvelopeWords = 10;
constexpr uint32_t kKeyWords = 9;
constexpr uint32_t kRegionWords = 6;
constexpr uint32_t kMaxWords = 100; // Envelope, up to 89 project words and the final end marker.

struct Word {
    const char* data = nullptr;
    uint32_t size = 0;

    bool Is(const char* name) const noexcept {
        return size == strlen(name) && memcmp(data, name, size) == 0;
    }
};

struct Line {
    Word words[kMaxWords]{};
    uint32_t count = 0;
};

bool Split(const char* text, uint32_t bytes, Line& line) noexcept {
    if (!text || !bytes || bytes > kCommandBytes) {
        return false;
    }
    uint32_t start = 0;
    for (uint32_t i = 0; i <= bytes; ++i) {
        if (i == bytes || text[i] == ' ') {
            if (i == start || line.count == kMaxWords) {
                return false;
            }
            line.words[line.count++] = {text + start, i - start};
            start = i + 1;
        } else if (text[i] < '!' || text[i] > '~') {
            return false;
        }
    }
    return true;
}

bool Decimal(Word word, uint64_t& out) noexcept {
    if (!word.size || (word.size > 1 && word.data[0] == '0')) {
        return false;
    }
    uint64_t value = 0;
    for (uint32_t i = 0; i < word.size; ++i) {
        const char c = word.data[i];
        if (c < '0' || c > '9') {
            return false;
        }
        const uint32_t digit = static_cast<uint32_t>(c - '0');
        if (value > (UINT64_MAX - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
    }
    out = value;
    return true;
}

bool Positive(Word word, uint64_t& out) noexcept {
    return Decimal(word, out) && out != 0;
}

bool Number(Word word, uint32_t& out) noexcept {
    uint64_t value = 0;
    if (!Decimal(word, value) || value > UINT32_MAX) {
        return false;
    }
    out = static_cast<uint32_t>(value);
    return true;
}

uint32_t Nibble(char c) noexcept {
    if (c >= '0' && c <= '9') {
        return static_cast<uint32_t>(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return static_cast<uint32_t>(c - 'a') + 10;
    }
    return 16;
}

bool Run(Word word, uint64_t& out) noexcept {
    if (word.size != 16) {
        return false;
    }
    uint64_t value = 0;
    for (uint32_t i = 0; i < word.size; ++i) {
        const uint32_t digit = Nibble(word.data[i]);
        if (digit > 15) {
            return false;
        }
        value = (value << 4) | digit;
    }
    out = value;
    return value != 0;
}

bool Digest(Word word, resources::Digest& out) noexcept {
    if (word.size != 2 * sizeof(out.bytes)) {
        return false;
    }
    for (uint32_t i = 0; i < word.size; i += 2) {
        const uint32_t hi = Nibble(word.data[i]);
        const uint32_t lo = Nibble(word.data[i + 1]);
        if (hi > 15 || lo > 15) {
            return false;
        }
        out.bytes[i / 2] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

template <typename T> struct Name {
    const char* text;
    T value;
};

template <typename T, size_t N> bool Match(Word word, const Name<T> (&names)[N], T& value) noexcept {
    for (const Name<T>& name : names) {
        if (word.Is(name.text)) {
            value = name.value;
            return true;
        }
    }
    return false;
}

constexpr Name<Op> kOps[]{
    {"query", Op::Query},   {"pause", Op::Pause},     {"resume", Op::Resume}, {"pump", Op::Pump},
    {"stop", Op::Stop},     {"detach", Op::Detach},   {"focus", Op::Focus},   {"suspend", Op::Suspend},
    {"inject", Op::Inject}, {"step", Op::Step},       {"move", Op::Move},     {"region", Op::Region},
    {"image", Op::Image},   {"project", Op::Project},
};
constexpr Name<Mode> kModes[]{
    {"plain", Mode::Plain},   {"overlay", Mode::Overlay}, {"shift", Mode::Shift},
    {"double", Mode::Double}, {"fail", Mode::Fail},       {"exit", Mode::Exit},
};
constexpr Name<Capture> kCaptures[]{
    {"off", Capture::Off},
    {"records", Capture::Records},
    {"pixels", Capture::Pixels},
    {"delay", Capture::Delay},
};
constexpr Name<InputKind> kEdges[]{{"press", InputKind::Press}, {"release", InputKind::Release}};
constexpr Name<bool> kRoles[]{{"control", true}, {"read", false}};
constexpr Name<bool> kFlags[]{{"0", false}, {"1", true}};

bool HistoryKey(const Word* fields, Key& key) noexcept {
    return Positive(fields[0], key.frame.frameId) && Positive(fields[1], key.submission) &&
           Positive(fields[2], key.target) && Positive(fields[3], key.targetGeneration) &&
           Positive(fields[4], key.token.device) && Positive(fields[5], key.token.epoch) &&
           Positive(fields[6], key.token.value) && Digest(fields[7], key.delivery) && Digest(fields[8], key.sourceMap);
}

bool ReadRegion(const Word* fields, Region& region) noexcept {
    graphics::Rect& area = region.area;
    return Number(fields[0], area.x) && Number(fields[1], area.y) && Number(fields[2], area.width) &&
           Number(fields[3], area.height) && Number(fields[4], region.first) && Number(fields[5], region.limit);
}

bool ProjectArguments(const Word* fields, uint32_t count, ProjectCall* call) noexcept {
    if (!call || !call->project || !call->project->command || count < 2 || !fields[count - 1].Is("end")) {
        return false;
    }
    // Reserve the standalone marker. The host supplies one complete line.
    for (uint32_t i = 0; i < count - 1; ++i) {
        const Word word = fields[i];
        if (word.Is("end")) {
            return false;
        }
        for (uint32_t j = 0; j < word.size; ++j) {
            const char c = word.data[j];
            if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9')) {
                return false;
            }
        }
    }
    // Borrow only the validated payload, without the space before the marker.
    const Word last = fields[count - 2];
    call->text = fields[0].data;
    call->size = static_cast<uint32_t>(last.data - call->text) + last.size;
    return true;
}

bool Arguments(const Word* fields, uint32_t count, Request& request, ProjectCall* call, ImagePart* part) noexcept {
    switch (request.op) {
        case Op::Query:
        case Op::Pause:
        case Op::Resume:
        case Op::Pump:
        case Op::Detach:
        case Op::Stop:
            return count == 0;
        case Op::Focus:
        case Op::Suspend:
            return count == 1 && Match(fields[0], kFlags, request.value);
        case Op::Inject:
            request.input.injected = true;
            return count == 3 && Positive(fields[0], request.input.generation) &&
                   Match(fields[1], kEdges, request.input.kind) && Number(fields[2], request.input.code) &&
                   request.input.code < 64;
        case Op::Step:
            return count == 2 && Match(fields[0], kModes, request.mode) && Match(fields[1], kCaptures, request.capture);
        case Op::Move:
            return count == 2 && Digest(fields[0], request.delivery) && Digest(fields[1], request.sourceMap);
        case Op::Region:
            return count == kKeyWords + kRegionWords && HistoryKey(fields, request.key) &&
                   ReadRegion(fields + kKeyWords, request.region);
        case Op::Image:
            if (count == kKeyWords) {
                return HistoryKey(fields, request.key);
            }
            return part && count == kKeyWords + 2 && HistoryKey(fields, request.key) &&
                   Number(fields[kKeyWords], part->first) && Number(fields[kKeyWords + 1], part->count) &&
                   part->count && part->count <= kImagePartPixels;
        case Op::Project:
            return ProjectArguments(fields, count, call);
        case Op::Hello:
            return false;
    }
    return false;
}

bool Read(const Line& line, Request& request, ProjectCall* call, ImagePart* part) noexcept {
    const Word* fields = line.words;
    if (fields[0].Is("HELLO")) {
        request.op = Op::Hello;
        return line.count == 4 && Number(fields[1], request.protocol) && Run(fields[2], request.run) &&
               Match(fields[3], kRoles, request.control);
    }
    Key& key = request.key;
    RuntimeToken& runtime = key.frame.runtime;
    if (line.count < kEnvelopeWords || !fields[0].Is("Q") || !Positive(fields[1], request.session) ||
        !Positive(fields[2], request.seq) || !Run(fields[3], request.run) || !Number(fields[4], runtime.id) ||
        !Number(fields[5], runtime.generation) || !Digest(fields[6], key.buildId) || !Digest(fields[7], key.revision) ||
        !Positive(fields[8], key.mount) || !Match(fields[9], kOps, request.op)) {
        return false;
    }
    key.token.runtime = runtime;
    return Arguments(fields + kEnvelopeWords, line.count - kEnvelopeWords, request, call, part);
}
} // namespace

Status Parse(const char* line, uint32_t size, Request& out, ProjectCall* call, ImagePart* part) noexcept {
    Line words{};
    Request request{};
    ImagePart parsed{};
    if (!Split(line, size, words) || !Read(words, request, call, part ? &parsed : nullptr)) {
        return Status::Invalid;
    }
    if (part) {
        *part = parsed;
    }
    out = request;
    return Status::Ok;
}
} // namespace nova::trace::detail
