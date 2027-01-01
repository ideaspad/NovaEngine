// CPU replay. Format on disk and at the test-only ABI is little-endian words.
#include "packet.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

namespace replay {
Row Decode(const uint32_t* source) noexcept {
    Row value{};
    memcpy(&value, source, sizeof(value));
    return value;
}

void Encode(uint32_t* target, const Row& row) noexcept {
    memcpy(target, &row, sizeof(row));
}

bool Valid(const uint32_t* packet, uint32_t words) noexcept {
    if (!packet || !words || !packet[0] || packet[0] > kCapacity || words != 1 + kRowWords * packet[0]) {
        return false;
    }
    for (uint32_t i = 0; i < packet[0]; ++i) {
        const auto* row = packet + 1 + i * kRowWords;
        for (uint32_t j = 0; j < 6; ++j) {
            if ((row[j] & 0x7f800000u) == 0x7f800000u) {
                return false;
            }
        }
        if (row[8] >= 16) {
            return false;
        }
        for (uint32_t j = 0; row[9] && j < i; ++j) {
            if (packet[1 + j * kRowWords + 9] == row[9]) {
                return false;
            }
        }
    }
    return true;
}

uint64_t Digest(const uint32_t* packet) noexcept {
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(packet);
    const uint32_t size = (1 + packet[0] * kRowWords) * sizeof(uint32_t);
    uint64_t digest = 14695981039346656037ull;
    for (uint32_t i = 0; i < size; ++i) {
        digest = (digest ^ bytes[i]) * 1099511628211ull;
    }
    return digest;
}
} // namespace replay

#if defined(NOVA_NATIVE)
#include "world_probe.hpp"
#else
#include <nova/direct.hpp>

// Force the complete installed Direct link closure without opening a GPU device.
extern "C" {
__declspec(dllexport) decltype(&nova::direct::Draw) NovaDirectEntry = &nova::direct::Draw;
}

namespace replay {
struct Command {
    nova::direct::Sprite sprite;
    uint32_t tag, texture, id;
};

// Real batch/lease resolution is performed by the separate GPU reader.
uint32_t Direct(const uint32_t* packet, uint32_t* target) noexcept {
    Command commands[kCapacity];
    uint32_t converted = 0;
    for (uint32_t i = 0; i < packet[0]; ++i) {
        const auto row = Decode(packet + 1 + i * kRowWords);
        commands[converted++] = {{{}, {}, row.m00, row.m01, row.x, row.m10, row.m11, row.y, row.attributes.rgba},
                                 row.attributes.tag, row.attributes.texture, row.attributes.id};
    }
    target[0] = converted;
    for (uint32_t i = 0; i < converted; ++i) {
        const auto& command = commands[i];
        const auto& m = command.sprite;
        Encode(target + 1 + i * kRowWords,
               {m.m00, m.m01, m.m02, m.m10, m.m11, m.m12, {m.rgba, command.tag, command.texture, command.id}});
    }
    return converted;
}
} // namespace replay
#endif

#if defined(NOVA_BRIDGE)
// Synchronous private harness ABI. Reject the whole batch before publishing a
// single word. Both the bytes and the receipt are caller-owned and disjoint.
extern "C" __declspec(dllexport) uint32_t NovaSubmit(const uint32_t* input, uint32_t words, uint32_t* output,
                                                   uint32_t capacity, uint64_t* receipt, uint32_t slots) noexcept {
    if (!output || !receipt || capacity < words || slots != 4) {
        return 1;
    }
    if (!replay::Valid(input, words)) {
        return 2;
    }
    const uint32_t converted = replay::Direct(input, output);
    ++receipt[0];
    receipt[1] += converted;
    receipt[2] += (1 + converted * replay::kRowWords) * sizeof(uint32_t);
    receipt[3] = replay::Digest(output);
    return 0;
}
#else
namespace replay {
struct Packet {
    uint32_t words[kWords];
};
struct Sample {
    uint64_t start, elapsed, digest;
    uint32_t entities;
};
static Packet input[kFrames]{}, output[kFrames]{};
static Sample samples[kFrames]{};

bool Read(FILE* source, uint32_t& peak) noexcept {
    for (auto& packet : input) {
        uint32_t& count = packet.words[0];
        if (fread(&count, sizeof(count), 1, source) != 1 || !count || count > kCapacity ||
            fread(packet.words + 1, sizeof(Row), count, source) != count) {
            return false;
        }
        if (count > peak) {
            peak = count;
        }
    }
    return fgetc(source) == EOF && !ferror(source);
}

uint64_t Nanoseconds(uint64_t frequency) noexcept {
    LARGE_INTEGER counter{};
    QueryPerformanceCounter(&counter);
    const uint64_t ticks = static_cast<uint64_t>(counter.QuadPart);
    return ticks / frequency * 1000000000ull + ticks % frequency * 1000000000ull / frequency;
}

bool Measure(uint32_t peak) noexcept {
    LARGE_INTEGER clock{};
    if (!QueryPerformanceFrequency(&clock) || clock.QuadPart <= 0) {
        return false;
    }
    const uint64_t frequency = static_cast<uint64_t>(clock.QuadPart);
#if defined(NOVA_NATIVE)
    NativeScene scene{};
    bool ok = scene.Open(peak);
#else
    bool ok = peak > 0;
#endif
    for (uint32_t i = 0; ok && i < kFrames; ++i) {
        const auto* source = input[i].words;
        auto* result = output[i].words;
        auto& sample = samples[i];
        sample.start = Nanoseconds(frequency);
        ok = Valid(source, 1 + source[0] * kRowWords);
        if (ok) {
#if defined(NOVA_NATIVE)
            ok = scene.Evaluate(source, result, sample.entities);
#else
            ok = Direct(source, result) == source[0];
#endif
        }
        sample.digest = Digest(result);
        sample.elapsed = Nanoseconds(frequency) - sample.start;
        if (!ok) {
            fprintf(stderr, "rejected frame %u\n", i + 1);
        }
    }
#if defined(NOVA_NATIVE)
    ok = scene.Close() && ok;
#endif
    return ok;
}

bool Write(const wchar_t* folder) noexcept {
    wchar_t path[32768]{};
    FILE* frames = nullptr;
    FILE* stats = nullptr;
    if (!CreateDirectoryW(folder, nullptr) || swprintf_s(path, L"%ls\\frames.bin", folder) < 0 ||
        _wfopen_s(&frames, path, L"wbx")) {
        return false;
    }
    if (swprintf_s(path, L"%ls\\stats.csv", folder) < 0 || _wfopen_s(&stats, path, L"wbx")) {
        fclose(frames);
        return false;
    }
    bool ok = fputs("frame,sprites,canonicalDigest,crossings,converted,copiedBytes,managedAllocBytes,nativeAllocBytes,"
                    "nativeAllocCount,startNs,elapsedNs,gcPauseNs,gcCollections,entities\n", stats) >= 0;
    for (uint32_t i = 0; ok && i < kFrames; ++i) {
        const auto& sample = samples[i];
        const uint32_t count = output[i].words[0];
        const uint32_t words = 1 + count * kRowWords;
        ok = fwrite(output[i].words, sizeof(uint32_t), words, frames) == words &&
             fprintf(stats, "%u,%u,%016llx,0,0,0,0,0,0,%llu,%llu,0,0,%u\n", i + 1, count,
                     sample.digest, sample.start, sample.elapsed, sample.entities) > 0;
    }
    return fclose(frames) == 0 && fclose(stats) == 0 && ok;
}
} // namespace replay

int wmain(int argc, wchar_t** argv) {
#if defined(NOVA_NATIVE)
    constexpr auto mode = L"native";
#else
    constexpr auto mode = L"direct";
#endif
    if (argc != 7 || wcscmp(argv[1], L"--mode") || wcscmp(argv[2], mode) || wcscmp(argv[3], L"--frames") ||
        wcscmp(argv[5], L"--out")) {
        return 2;
    }
    uint32_t peak = 0;
    FILE* file = nullptr;
    if (_wfopen_s(&file, argv[4], L"rb")) {
        return 3;
    }
    const bool complete = replay::Read(file, peak);
    if (fclose(file) || !complete || !replay::Measure(peak)) {
        return 4;
    }
    return replay::Write(argv[6]) ? 0 : 5;
}
#endif
