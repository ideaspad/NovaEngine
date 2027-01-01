#include "surface.hpp"

#include "application_port.hpp"

#include <wchar.h>

namespace surface {
namespace res = nova::resources;
namespace draw = nova::direct;
using nova::Status;
constexpr uint32_t kDeliveryAbi = 3;

// Pin four read-only disk handles until the runtime releases its source.
// Workers borrow the handles. Serialize each seek/read pair independently
// of the owner gate, including during shutdown.
struct Files {
    struct Entry {
        HANDLE file = nullptr;
        uint64_t bytes = 0;
    };
    static constexpr uint32_t kFileSlots = static_cast<uint32_t>(res::File::OnDemand) + 1;
    Entry entries[kFileSlots]{};
    SRWLOCK io = SRWLOCK_INIT;
    uint32_t references = 0;

    Status Open(const wchar_t* root) noexcept {
        constexpr const wchar_t* names[]{L"", L"delivery.json", L"catalog.json", L"startup.pack", L"onDemand.pack"};
        static_assert(kFileSlots == sizeof(names) / sizeof(names[0]));
        wchar_t path[32768];
        for (uint32_t i = 1; i < kFileSlots; ++i) {
            if (_snwprintf_s(path, _TRUNCATE, L"%ls\\%ls", root, names[i]) < 0) {
                return Status::Capacity;
            }
            const HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                            FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (file == INVALID_HANDLE_VALUE) {
                return Status::Unavailable;
            }
            entries[i].file = file;
            BY_HANDLE_FILE_INFORMATION info{};
            if (GetFileType(file) != FILE_TYPE_DISK || !GetFileInformationByHandle(file, &info) ||
                (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
                return Status::Invalid;
            }
            entries[i].bytes = (uint64_t{info.nFileSizeHigh} << 32) | info.nFileSizeLow;
        }
        return Status::Ok;
    }

    bool Close() noexcept {
        bool ok = references == 0;
        for (Entry& entry : entries) {
            if (entry.file) {
                ok = CloseHandle(entry.file) && ok;
                entry = {};
            }
        }
        return ok;
    }

    static Status Retain(void* context) noexcept {
        ++static_cast<Files*>(context)->references;
        return Status::Ok;
    }
    static void Drop(void* context) noexcept {
        --static_cast<Files*>(context)->references;
    }
    static Status Size(void* context, res::File file, uint64_t& bytes) noexcept {
        bytes = 0;
        if (file < res::File::Delivery || file > res::File::OnDemand) {
            return Status::Invalid;
        }
        bytes = static_cast<Files*>(context)->entries[static_cast<uint32_t>(file)].bytes;
        return Status::Ok;
    }
    static Status Read(void* context, res::File file, uint64_t, uint64_t offset, uint8_t* dst,
                       uint32_t count, uint32_t& actual) noexcept {
        actual = 0;
        uint64_t bytes = 0;
        if (Size(context, file, bytes) != Status::Ok || (!dst && count) || offset > bytes || offset > INT64_MAX) {
            return Status::Invalid;
        }
        if (!count || offset == bytes) {
            return Status::Ok;
        }
        Files& self = *static_cast<Files*>(context);
        const HANDLE handle = self.entries[static_cast<uint32_t>(file)].file;
        LARGE_INTEGER start{};
        start.QuadPart = static_cast<int64_t>(offset);
        DWORD read = 0;
        AcquireSRWLockExclusive(&self.io);
        const bool ok = SetFilePointerEx(handle, start, nullptr, FILE_BEGIN) &&
                        ReadFile(handle, dst, count, &read, nullptr);
        ReleaseSRWLockExclusive(&self.io);
        actual = read;
        return ok ? Status::Ok : Status::Failed;
    }
};

struct Session {
    bool ownsResources = false;
    Files files{};
    nova::RuntimeToken runtime{};
    res::ServiceConfig resources{};
    draw::Config surface{};
    draw::Sprite slots[kSlots]{};
    uint64_t lastNs = 0;
};
static Session app{};

static Status Lifecycle(void* context, nova::RuntimeToken runtime, nova::Stage stage) noexcept {
    Session& session = *static_cast<Session*>(context);
    if (stage != nova::Stage::Start && !session.ownsResources) {
        return Status::Ok;
    }
    return res::ResourceService(&session.resources, runtime, stage, session.ownsResources);
}

uint32_t Start(const wchar_t* root, const Digest& compatibilityPin, const Digest& deliveryPin, uint64_t firstGuid) noexcept {
    res::Digest compatibility{};
    res::Digest delivery{};
    static_assert(sizeof(compatibility.bytes) == sizeof(compatibilityPin.bytes));
    memcpy(compatibility.bytes, compatibilityPin.bytes, sizeof(compatibility.bytes));
    memcpy(delivery.bytes, deliveryPin.bytes, sizeof(delivery.bytes));
    app.surface = {owner.window, owner.width, owner.height};
    Status status = app.files.Open(root);
    if (status != Status::Ok) {
        return Error(Step::Files, status);
    }
    const nova::RuntimeConfig config{&app, Lifecycle};
    status = nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, app.runtime);
    if (status != Status::Ok) {
        return Error(Step::Create, status);
    }
    status = nova::Start(app.runtime);
    if (status != Status::Ok || !app.resources.store) {
        return Error(Step::Start, status);
    }
    res::Store& store = *app.resources.store;
    const res::Source source{&app.files, Files::Retain, Files::Drop, Files::Size, Files::Read};
    const res::MountInput input{source, res::Target::Windows, res::Profile::Shipping,
                                kDeliveryAbi, compatibility, delivery};
    res::MountInfo info{};
    status = res::Mount(store, input, info).status;
    if (status != Status::Ok) {
        return Error(Step::Mount, status);
    }
    status = res::EnableChanges(store).status;
    if (status != Status::Ok) {
        return Error(Step::Enable, status);
    }
    status = draw::detail::OpenApplicationV1(store, app.surface);
    if (status != Status::Ok) {
        return Error(Step::Display, status);
    }
    for (uint32_t i = 0; i < kSlots; ++i) {
        const res::Key key{firstGuid + i, 0, 0, res::Kind::Texture};
        draw::Sprite& slot = app.slots[i];
        status = res::Track(store, {key}, slot.batch).status;
        if (status != Status::Ok) {
            return Error(Step::Track, status);
        }
        status = res::AcquireBatch(store, slot.batch, slot.texture).status;
        if (status != Status::Ok) {
            return Error(Step::Acquire, status);
        }
    }
    return 0;
}

// On a drain timeout retain the complete configuration. Close can be retried
// on the owner thread. No callback can outlive successful runtime release.
uint32_t Stop() noexcept {
    uint32_t error = 0;
    if (app.resources.store) {
        for (draw::Sprite& slot : app.slots) {
            if (slot.texture.serial) {
                const Status status = res::Release(*app.resources.store, slot.texture).status;
                if (!error && status != Status::Ok) {
                    error = Error(Step::ReleaseTexture, status);
                }
            }
            if (slot.batch.serial) {
                const Status status = res::Untrack(*app.resources.store, slot.batch).status;
                if (!error && status != Status::Ok) {
                    error = Error(Step::Untrack, status);
                }
            }
        }
    }
    if (app.runtime.id) {
        Status status = nova::RequestStop(app.runtime);
        if (status != Status::Ok) {
            return Error(Step::Stop, status);
        }
        const ULONGLONG start = GetTickCount64();
        for (;;) {
            status = nova::Pump(app.runtime);
            if (!error && status != Status::Ok && status != Status::Pending) {
                error = Error(Step::Drain, status);
            }
            const Status released = nova::Release(app.runtime);
            if (released == Status::Ok) {
                break;
            }
            if (released != Status::Pending || GetTickCount64() - start >= 30000) {
                return Error(Step::ReleaseRuntime, released);
            }
            Sleep(1);
        }
    }
    const bool closed = app.files.Close();
    if (!error && (!closed || app.ownsResources || app.resources.store || app.surface.display)) {
        error = Error(Step::Cleanup, Status::Failed);
    }
    app = {};
    return error;
}

struct Frame {
    draw::Sprite sprites[kSprites]{};
    uint32_t count = 0;
    draw::Pixels pixels{};
    draw::Receipt receipt{};
    Status submitted = Status::Unavailable;
};

static Status Ready(void*, const nova::FrameView&) noexcept {
    return Status::Ok; // The caller already ran the game and supplied its frame.
}

static Status Submit(void* context, nova::FrameToken token) noexcept {
    Frame& frame = *static_cast<Frame*>(context);
    frame.submitted = draw::Draw(*app.surface.display, token, frame.sprites, frame.count, frame.pixels, frame.receipt);
    return frame.submitted;
}

uint32_t Draw(const uint32_t* rows, uint32_t count, uint8_t* rgba, uint64_t bytes, NovaSurfaceReceipt& receipt) noexcept {
    Frame frame{};
    frame.count = count;
    frame.pixels = {rgba, bytes};
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t* row = rows + i * kWords;
        frame.sprites[i] = app.slots[row[8]];
        Apply(frame.sprites[i], row);
    }
    Status status = nova::Pump(app.runtime);
    if (status != Status::Ok) {
        return Error(Step::Pump, status);
    }
    const uint64_t now = GetTickCount64() * 1000000ull;
    app.lastNs = now > app.lastNs ? now : app.lastNs + 1;
    nova::FrameToken token{};
    status = nova::BeginFrame(app.runtime, {app.lastNs}, token);
    if (status != Status::Ok) {
        return Error(Step::Begin, status);
    }
    nova::FrameReport report{};
    const Status dispatched = nova::DispatchFrame(app.runtime, token, {&frame, Ready, Submit});
    const Status ended = nova::EndFrame(app.runtime, token, report);
    const draw::Receipt& rc = frame.receipt;
    receipt = {rc.frame.frameId, rc.device, rc.epoch, rc.completion, rc.adapterVendor, rc.adapterDevice,
                rc.records, rc.drawCalls, report.submitted ? 1u : 0u, rc.readback == Status::Ok ? 1u : 0u,
                rc.present == Status::Ok ? 1u : 0u};
    if (dispatched != Status::Ok) {
        return Error(Step::Dispatch, dispatched);
    }
    if (frame.submitted != Status::Ok) {
        return Error(Step::Submit, frame.submitted);
    }
    if (ended != Status::Ok) {
        return Error(Step::End, ended);
    }
    if (rc.readback != Status::Ok) {
        return Error(Step::Readback, rc.readback);
    }
    if (rc.present != Status::Ok) {
        return Error(Step::Present, rc.present);
    }
    if (!report.entered || !report.closed || !report.submitted || report.token != token || rc.frame != token ||
        rc.version != frame.sprites[0].texture.version) {
        return Error(Step::Receipt, Status::Failed);
    }
    return 0;
}

} // namespace surface
