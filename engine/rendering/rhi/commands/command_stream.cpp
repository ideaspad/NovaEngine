#include "commands/command_stream.hpp"

#include <utility>

namespace nova::rhi {

namespace {

#if defined(__clang__) || defined(__GNUC__)
#define NOVA_RHI_NOINLINE [[gnu::noinline]]
#elif defined(_MSC_VER)
#define NOVA_RHI_NOINLINE [[msvc::noinline]]
#else
#define NOVA_RHI_NOINLINE
#endif

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
#define NOVA_RHI_CMD_MSG(lit) ""
#else
#define NOVA_RHI_CMD_MSG(lit) lit
#endif

[[nodiscard]] NOVA_RHI_NOINLINE Error MakeStreamError(ErrorCode code, const char* message, u32 position) noexcept {
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
    (void)message;
    return Error{code, StringView(), StringView(), position};
#else
    return Error{code, StringView("RHI.CommandStream"), StringView(message), position};
#endif
}

[[nodiscard]] NOVA_RHI_NOINLINE CommandStreamValidationResult FailValidation(
        ErrorCode code, const char* msg, StringView msgView, size_t byteOff, u32 cmdPos, u32 parsed,
        u32 consumed) noexcept {
    CommandStreamValidationResult result{};
    result.ok = false;
    result.code = code;
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
    (void)msg;
    (void)msgView;
    result.message = "";
    result.messageView = StringView();
#else
    result.message = msg != nullptr ? msg : "";
    result.messageView = !msgView.IsEmpty() ? msgView : StringView(result.message);
#endif
    result.byteOffset = byteOff;
    result.commandPosition = cmdPos;
    result.parsedCommands = parsed;
    result.consumedBarriers = consumed;
    return result;
}

constexpr CommandOpSpec kCommandOpSpecs[] = {
    {CommandOp::BeginRenderPass, NOVA_RHI_CMD_MSG("BeginRenderPass"),
     static_cast<u32>(sizeof(CommandBeginRenderPassPayload)), CommandOpScope::OutsideRenderPass, true, false, true,
     true},
    {CommandOp::EndRenderPass, NOVA_RHI_CMD_MSG("EndRenderPass"),
     static_cast<u32>(sizeof(CommandEndRenderPassPayload)), CommandOpScope::InsideRenderPass, false, true, false,
     false},
    {CommandOp::SetPipeline, NOVA_RHI_CMD_MSG("SetPipeline"),
     static_cast<u32>(sizeof(CommandSetPipelinePayload)), CommandOpScope::InsideRenderPass, false, false, true, false},
    {CommandOp::SetBindGroup, NOVA_RHI_CMD_MSG("SetBindGroup"),
     static_cast<u32>(sizeof(CommandSetBindGroupPayload)), CommandOpScope::InsideRenderPass, false, false, true, false},
    {CommandOp::SetVertexBuffer, NOVA_RHI_CMD_MSG("SetVertexBuffer"),
     static_cast<u32>(sizeof(CommandSetVertexBufferPayload)), CommandOpScope::InsideRenderPass, false, false, true,
     false},
    {CommandOp::SetIndexBuffer, NOVA_RHI_CMD_MSG("SetIndexBuffer"),
     static_cast<u32>(sizeof(CommandSetIndexBufferPayload)), CommandOpScope::InsideRenderPass, false, false, true,
     false},
    {CommandOp::SetViewport, NOVA_RHI_CMD_MSG("SetViewport"),
     static_cast<u32>(sizeof(CommandSetViewportPayload)), CommandOpScope::InsideRenderPass, false, false, false, false},
    {CommandOp::SetScissor, NOVA_RHI_CMD_MSG("SetScissor"),
     static_cast<u32>(sizeof(CommandSetScissorPayload)), CommandOpScope::InsideRenderPass, false, false, false, false},
    {CommandOp::Draw, NOVA_RHI_CMD_MSG("Draw"), static_cast<u32>(sizeof(CommandDrawPayload)),
     CommandOpScope::InsideRenderPass, false, false, true, true},
    {CommandOp::DrawIndexed, NOVA_RHI_CMD_MSG("DrawIndexed"), static_cast<u32>(sizeof(CommandDrawIndexedPayload)),
     CommandOpScope::InsideRenderPass, false, false, true, true},
    {CommandOp::CopyBufferToBuffer, NOVA_RHI_CMD_MSG("CopyBufferToBuffer"),
     static_cast<u32>(sizeof(CommandCopyBufferToBufferPayload)), CommandOpScope::OutsideRenderPass, false, false, true,
     true},
    {CommandOp::CopyBufferToTexture, NOVA_RHI_CMD_MSG("CopyBufferToTexture"),
     static_cast<u32>(sizeof(CommandCopyBufferToTexturePayload)), CommandOpScope::OutsideRenderPass, false, false, true,
     true},
    {CommandOp::Barriers, NOVA_RHI_CMD_MSG("Barriers"), static_cast<u32>(sizeof(CommandBarriersPayload)),
     CommandOpScope::OutsideRenderPass, false, false, false, false},
};

static_assert(sizeof(kCommandOpSpecs) / sizeof(kCommandOpSpecs[0]) == static_cast<size_t>(CommandOp::Barriers),
              "kCommandOpSpecs must cover every CommandOp enumerator 1..Barriers");

[[nodiscard]] bool IsFiniteF32(float value) noexcept {
    u32 bits = 0;
    memcpy(&bits, &value, sizeof(bits));
    return (bits & 0x7F800000u) != 0x7F800000u;
}

[[nodiscard]] bool IsValidLoadOp(LoadOp op) noexcept {
    return static_cast<u8>(op) <= static_cast<u8>(LoadOp::Discard);
}

[[nodiscard]] bool IsValidStoreOp(StoreOp op) noexcept {
    return static_cast<u8>(op) <= static_cast<u8>(StoreOp::Discard);
}

[[nodiscard]] NOVA_RHI_NOINLINE bool ValidateStructuralPayload(const CommandRecordView& view, ErrorCode& outCode,
                                                               const char*& outMessage) noexcept {
    switch (view.op) {
        case CommandOp::BeginRenderPass: {
            CommandBeginRenderPassPayload p{};
            if (!view.ReadPayload(p)) {
                outCode = ErrorCode::InvalidArgument;
                outMessage = NOVA_RHI_CMD_MSG("malformed BeginRenderPass payload");
                return false;
            }
            if (p.colorCount > kMaxRenderPassColorAttachments || p.hasDepth > 1u ||
                (p.colorCount == 0u && p.hasDepth == 0u)) {
                outCode = ErrorCode::InvalidArgument;
                outMessage = NOVA_RHI_CMD_MSG("BeginRenderPass attachment counts out of range");
                return false;
            }
            for (u32 i = 0; i < p.colorCount; ++i) {
                const RenderPassColorAttachment& att = p.colorAttachments[i];
                if (!IsValidLoadOp(att.loadOp) || !IsValidStoreOp(att.storeOp)) {
                    outCode = ErrorCode::UnsupportedPlatform;
                    outMessage = NOVA_RHI_CMD_MSG("BeginRenderPass attachment load/store op invalid");
                    return false;
                }
                const ColorF& c = att.clearValue;
                if (!IsFiniteF32(c.r) || !IsFiniteF32(c.g) || !IsFiniteF32(c.b) || !IsFiniteF32(c.a)) {
                    outCode = ErrorCode::InvalidArgument;
                    outMessage = NOVA_RHI_CMD_MSG("BeginRenderPass clear color is non-finite");
                    return false;
                }
            }
            if (p.hasDepth != 0u) {
                if (!IsValidLoadOp(p.depthAttachment.depthLoadOp) ||
                    !IsValidStoreOp(p.depthAttachment.depthStoreOp) ||
                    !IsValidLoadOp(p.depthAttachment.stencilLoadOp) ||
                    !IsValidStoreOp(p.depthAttachment.stencilStoreOp)) {
                    outCode = ErrorCode::UnsupportedPlatform;
                    outMessage = NOVA_RHI_CMD_MSG("BeginRenderPass depth/stencil load/store op invalid");
                    return false;
                }
                const float d = p.depthAttachment.depthClearValue;
                if (!IsFiniteF32(d) || d < 0.0f || d > 1.0f) {
                    outCode = ErrorCode::InvalidArgument;
                    outMessage = NOVA_RHI_CMD_MSG("BeginRenderPass depth clear value out of range");
                    return false;
                }
            }
            return true;
        }
        case CommandOp::SetBindGroup: {
            CommandSetBindGroupPayload p{};
            if (!view.ReadPayload(p) || p.dynamicOffsetCount > kMaxDynamicOffsets) {
                outCode = ErrorCode::InvalidArgument;
                outMessage = NOVA_RHI_CMD_MSG("SetBindGroup dynamicOffsetCount exceeds limit");
                return false;
            }
            return true;
        }
        case CommandOp::SetIndexBuffer: {
            CommandSetIndexBufferPayload p{};
            if (!view.ReadPayload(p) || static_cast<u8>(p.format) > static_cast<u8>(IndexFormat::Uint32)) {
                outCode = ErrorCode::UnsupportedPlatform;
                outMessage = NOVA_RHI_CMD_MSG("SetIndexBuffer format is invalid");
                return false;
            }
            return true;
        }
        case CommandOp::SetViewport: {
            CommandSetViewportPayload p{};
            if (!view.ReadPayload(p) || !IsFiniteF32(p.viewport.x) || !IsFiniteF32(p.viewport.y) ||
                !IsFiniteF32(p.viewport.width) || !IsFiniteF32(p.viewport.height) ||
                !IsFiniteF32(p.viewport.minDepth) || !IsFiniteF32(p.viewport.maxDepth) || p.viewport.x < 0.0f ||
                p.viewport.y < 0.0f || p.viewport.width <= 0.0f || p.viewport.height <= 0.0f ||
                p.viewport.minDepth < 0.0f || p.viewport.maxDepth > 1.0f || p.viewport.minDepth > p.viewport.maxDepth) {
                outCode = ErrorCode::InvalidArgument;
                outMessage = NOVA_RHI_CMD_MSG("SetViewport payload is invalid or non-finite");
                return false;
            }
            return true;
        }
        case CommandOp::SetScissor: {
            CommandSetScissorPayload p{};
            if (!view.ReadPayload(p) || p.scissor.x < 0 || p.scissor.y < 0 || p.scissor.width == 0u ||
                p.scissor.height == 0u) {
                outCode = ErrorCode::InvalidArgument;
                outMessage = NOVA_RHI_CMD_MSG("SetScissor rect is empty or negative");
                return false;
            }
            return true;
        }
        case CommandOp::Draw: {
            CommandDrawPayload p{};
            if (!view.ReadPayload(p) || p.firstVertex > UINT32_MAX - p.vertexCount ||
                p.firstInstance > UINT32_MAX - p.instanceCount) {
                outCode = ErrorCode::SizeOverflow;
                outMessage = NOVA_RHI_CMD_MSG("Draw vertex or instance range overflow");
                return false;
            }
            return true;
        }
        case CommandOp::DrawIndexed: {
            CommandDrawIndexedPayload p{};
            if (!view.ReadPayload(p) || p.firstIndex > UINT32_MAX - p.indexCount ||
                p.firstInstance > UINT32_MAX - p.instanceCount) {
                outCode = ErrorCode::SizeOverflow;
                outMessage = NOVA_RHI_CMD_MSG("DrawIndexed index or instance range overflow");
                return false;
            }
            return true;
        }
        case CommandOp::CopyBufferToBuffer: {
            CommandCopyBufferToBufferPayload p{};
            if (!view.ReadPayload(p) || p.size == 0u) {
                outCode = ErrorCode::InvalidArgument;
                outMessage = NOVA_RHI_CMD_MSG("CopyBufferToBuffer size is zero");
                return false;
            }
            if (p.sourceOffset > UINT64_MAX - p.size || p.destinationOffset > UINT64_MAX - p.size) {
                outCode = ErrorCode::SizeOverflow;
                outMessage = NOVA_RHI_CMD_MSG("CopyBufferToBuffer range overflow");
                return false;
            }
            return true;
        }
        default:
            return true;
    }
}

} // namespace

const CommandOpSpec* FindCommandOpSpec(u16 rawOp) noexcept {
    if (rawOp < 1u || rawOp > static_cast<u16>(CommandOp::Barriers)) {
        return nullptr;
    }
    return &kCommandOpSpecs[rawOp - 1u];
}

Result<void> CommandStream::Initialize(AllocatorContext allocator, size_t capacityBytes,
                                       u32 commandLimit) noexcept {
    if (!allocator.IsValid() || capacityBytes < kCommandRecordAlignment || commandLimit == 0u) {
        return Result<void>::Failure(MakeStreamError(
                ErrorCode::InvalidArgument, NOVA_RHI_CMD_MSG("invalid command stream parameters"), 1));
    }
    LinearArena candidate(allocator, capacityBytes, kCommandRecordAlignment);
    if (!candidate.IsValid()) {
        return Result<void>::Failure(
                MakeStreamError(ErrorCode::OutOfMemory, NOVA_RHI_CMD_MSG("command arena allocation failed"), 1));
    }
    m_arena = std::move(candidate);
    m_commandCount = 0;
    m_commandLimit = commandLimit;
    m_failureCount = 0;
    return Result<void>::Success();
}

void CommandStream::Reset() noexcept {
    m_arena.Reset();
    m_commandCount = 0;
}

Result<size_t> CommandStream::Append(CommandOp op, const void* payload, size_t payloadSize) noexcept {
    if (!m_arena.IsValid()) {
        ++m_failureCount;
        return Result<size_t>::Failure(
                MakeStreamError(ErrorCode::InvalidState, NOVA_RHI_CMD_MSG("command stream not initialized"), 1));
    }
    const CommandOpSpec* spec = FindCommandOpSpec(op);
    if (spec == nullptr) {
        ++m_failureCount;
        return Result<size_t>::Failure(
                MakeStreamError(ErrorCode::InvalidArgument, NOVA_RHI_CMD_MSG("unknown command opcode"), 2));
    }
    if (payloadSize != 0 && payload == nullptr) {
        ++m_failureCount;
        return Result<size_t>::Failure(
                MakeStreamError(ErrorCode::InvalidArgument, NOVA_RHI_CMD_MSG("null payload with nonzero size"), 2));
    }
    if (payloadSize > kMaxCommandPayloadBytes || payloadSize != spec->payloadSize) {
        ++m_failureCount;
        return Result<size_t>::Failure(
                MakeStreamError(ErrorCode::InvalidArgument, NOVA_RHI_CMD_MSG("command payload size mismatch"), 3));
    }
    if (m_commandCount >= m_commandLimit) {
        ++m_failureCount;
        return Result<size_t>::Failure(MakeStreamError(
                ErrorCode::OutOfCapacity, NOVA_RHI_CMD_MSG("command stream commandLimit exceeded"), 4));
    }
    const size_t stride = CommandRecordStride(payloadSize);
    if (stride == 0u) {
        ++m_failureCount;
        return Result<size_t>::Failure(
                MakeStreamError(ErrorCode::InvalidArgument, NOVA_RHI_CMD_MSG("command record stride overflow"), 3));
    }
    void* block = nullptr;
    if (!m_arena.TryAllocate(stride, kCommandRecordAlignment, block)) {
        ++m_failureCount;
        return Result<size_t>::Failure(MakeStreamError(
                ErrorCode::OutOfCapacity, NOVA_RHI_CMD_MSG("command arena does not have room for whole record"), 4));
    }
    const size_t byteOffset = static_cast<size_t>(static_cast<const u8*>(block) - Data());
    CommandRecordHeader header;
    header.op = static_cast<u16>(op);
    header.flags = 0;
    header.payloadSize = static_cast<u32>(payloadSize);
    memcpy(block, &header, sizeof(header));
    u8* payloadDestination = static_cast<u8*>(block) + sizeof(CommandRecordHeader);
    if (payloadSize != 0) {
        memcpy(payloadDestination, payload, payloadSize);
    }
    if (payloadSize + sizeof(CommandRecordHeader) < stride) {
        const size_t padding = stride - payloadSize - sizeof(CommandRecordHeader);
        memset(payloadDestination + payloadSize, 0, padding);
    }
    ++m_commandCount;
    return Result<size_t>::Success(byteOffset);
}

bool CommandStreamReader::Next(CommandRecordView& out) noexcept {
    if (m_bytes.Data() == nullptr || m_offset > m_bytes.Size() ||
        sizeof(CommandRecordHeader) > m_bytes.Size() - m_offset) {
        return false;
    }
    CommandRecordHeader header;
    memcpy(&header, m_bytes.Data() + m_offset, sizeof(header));
    if (header.payloadSize > kMaxCommandPayloadBytes ||
        sizeof(CommandRecordHeader) + header.payloadSize > m_bytes.Size() - m_offset) {
        return false;
    }
    const size_t stride = CommandRecordStride(header.payloadSize);
    if (stride == 0u || stride > m_bytes.Size() - m_offset) {
        return false;
    }
    out.op = static_cast<CommandOp>(header.op);
    out.flags = header.flags;
    out.payload = m_bytes.Data() + m_offset + sizeof(CommandRecordHeader);
    out.payloadSize = header.payloadSize;
    out.byteOffset = m_offset;
    out.commandIndex = m_index;
    m_offset += stride;
    ++m_index;
    return true;
}

CommandStreamValidationResult ValidateCommandStream(Span<const u8> bytes, u32 expectedCommandCount,
                                                    size_t barrierTableCount, CommandRecordCallback perRecordCheck,
                                                    void* userData) noexcept {
    CommandStreamValidationResult result{};

    if (bytes.Size() != 0 && bytes.Data() == nullptr) {
        return FailValidation(ErrorCode::InvalidArgument, NOVA_RHI_CMD_MSG("command stream has null byte pointer"),
                              StringView(), 0, 0, 0, 0);
    }
    if (barrierTableCount > static_cast<size_t>(UINT32_MAX)) {
        return FailValidation(ErrorCode::OutOfCapacity, NOVA_RHI_CMD_MSG("barrier table count exceeds 32-bit limit"),
                              StringView(), 0, 0, 0, 0);
    }

    size_t offset = 0;
    u32 index = 0;
    u32 barrierCursor = 0;
    bool inPass = false;

    while (offset < bytes.Size()) {
        if (index == UINT32_MAX) {
            return FailValidation(ErrorCode::OutOfCapacity,
                                  NOVA_RHI_CMD_MSG("command stream exceeds maximum command count"), StringView(),
                                  offset, index, index, barrierCursor);
        }
        const size_t remaining = bytes.Size() - offset;
        if (remaining < sizeof(CommandRecordHeader)) {
            return FailValidation(ErrorCode::InvalidArgument, NOVA_RHI_CMD_MSG("truncated command header in stream"),
                                  StringView(), offset, index + 1u, index, barrierCursor);
        }
        CommandRecordHeader header{};
        memcpy(&header, bytes.Data() + offset, sizeof(header));
        if (header.flags != 0u) {
            return FailValidation(ErrorCode::InvalidArgument, NOVA_RHI_CMD_MSG("nonzero command record flags"),
                                  StringView(), offset, index + 1u, index, barrierCursor);
        }
        const CommandOpSpec* spec = FindCommandOpSpec(header.op);
        if (spec == nullptr) {
            return FailValidation(ErrorCode::InvalidArgument, NOVA_RHI_CMD_MSG("unknown command opcode in stream"),
                                  StringView(), offset, index + 1u, index, barrierCursor);
        }
        if (header.payloadSize > kMaxCommandPayloadBytes || header.payloadSize != spec->payloadSize) {
            return FailValidation(ErrorCode::InvalidArgument,
                                  NOVA_RHI_CMD_MSG("command payload length does not match opcode"), StringView(),
                                  offset, index + 1u, index, barrierCursor);
        }
        const size_t stride = CommandRecordStride(header.payloadSize);
        if (stride == 0u || stride > remaining) {
            return FailValidation(ErrorCode::InvalidArgument, NOVA_RHI_CMD_MSG("truncated command record in stream"),
                                  StringView(), offset, index + 1u, index, barrierCursor);
        }
        const size_t payloadEnd = sizeof(CommandRecordHeader) + header.payloadSize;
        for (size_t pad = payloadEnd; pad < stride; ++pad) {
            if (bytes.Data()[offset + pad] != 0u) {
                return FailValidation(ErrorCode::InvalidArgument,
                                      NOVA_RHI_CMD_MSG("nonzero padding byte in command record"), StringView(), offset,
                                      index + 1u, index, barrierCursor);
            }
        }
        if (spec->scope == CommandOpScope::OutsideRenderPass && inPass) {
            return FailValidation(ErrorCode::InvalidState,
                                  NOVA_RHI_CMD_MSG("outside-pass command recorded inside render pass"), StringView(),
                                  offset, index + 1u, index, barrierCursor);
        }
        if (spec->scope == CommandOpScope::InsideRenderPass && !inPass) {
            return FailValidation(ErrorCode::InvalidState,
                                  NOVA_RHI_CMD_MSG("inside-pass command recorded outside render pass"), StringView(),
                                  offset, index + 1u, index, barrierCursor);
        }

        CommandRecordView view{};
        view.op = spec->op;
        view.flags = header.flags;
        view.payload = bytes.Data() + offset + sizeof(CommandRecordHeader);
        view.payloadSize = header.payloadSize;
        view.byteOffset = offset;
        view.commandIndex = index;

        ErrorCode payloadCode = ErrorCode::Ok;
        const char* payloadMsg = nullptr;
        if (!ValidateStructuralPayload(view, payloadCode, payloadMsg)) {
            return FailValidation(payloadCode, payloadMsg, StringView(), offset, index + 1u, index, barrierCursor);
        }

        u32 pendingBarrierAdvance = 0;
        if (spec->op == CommandOp::Barriers) {
            CommandBarriersPayload payload{};
            if (!view.ReadPayload(payload) || payload.count == 0u ||
                static_cast<size_t>(payload.first) > barrierTableCount ||
                static_cast<size_t>(payload.count) > barrierTableCount - static_cast<size_t>(payload.first) ||
                payload.first != barrierCursor) {
                return FailValidation(ErrorCode::InvalidArgument,
                                      NOVA_RHI_CMD_MSG("in-stream barrier range invalid or out of cursor order"),
                                      StringView(), offset, index + 1u, index, barrierCursor);
            }
            pendingBarrierAdvance = payload.count;
        }

        if (perRecordCheck != nullptr) {
            const Result<void> check = perRecordCheck(userData, view, *spec);
            if (check.IsErr()) {
                const StringView errMsg = check.GetError().message;
                const char* cMsg = (errMsg.Data() != nullptr && !errMsg.IsEmpty())
                                           ? errMsg.Data()
                                           : NOVA_RHI_CMD_MSG("command semantic validation failed");
                return FailValidation(check.Code(), cMsg, errMsg, offset, index + 1u, index, barrierCursor);
            }
        }

        barrierCursor += pendingBarrierAdvance;
        if (spec->beginsPass) {
            inPass = true;
        } else if (spec->endsPass) {
            inPass = false;
        }
        offset += stride;
        ++index;
    }

    result.parsedCommands = index;
    result.consumedBarriers = barrierCursor;

    if (inPass) {
        return FailValidation(ErrorCode::InvalidState,
                              NOVA_RHI_CMD_MSG("command stream ended with an unclosed render pass"), StringView(),
                              bytes.Size(), index, index, barrierCursor);
    }
    if (index != expectedCommandCount) {
        return FailValidation(ErrorCode::InvalidState, NOVA_RHI_CMD_MSG("command stream count does not match header"),
                              StringView(), bytes.Size(), index, index, barrierCursor);
    }
    if (static_cast<size_t>(barrierCursor) != barrierTableCount) {
        return FailValidation(ErrorCode::InvalidState, NOVA_RHI_CMD_MSG("command stream left unconsumed tail barriers"),
                              StringView(), bytes.Size(), index, index, barrierCursor);
    }

    result.ok = true;
    return result;
}

#undef NOVA_RHI_CMD_MSG
#undef NOVA_RHI_NOINLINE

const char* CommandOpName(CommandOp op) noexcept {
    const CommandOpSpec* spec = FindCommandOpSpec(op);
    return spec != nullptr ? spec->name : "Unknown";
}

} // namespace nova::rhi
