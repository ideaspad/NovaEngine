#include "commands/command_stream.hpp"

namespace nova::rhi {

Result<void> CommandStream::Initialize(AllocatorContext allocator, size_t capacityBytes) noexcept {
    m_arena = LinearArena(allocator, capacityBytes, kCommandRecordAlignment);
    m_commandCount = 0;
    m_failureCount = 0;
    if (!m_arena.IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.CommandStream"),
                                           StringView("command arena allocation failed"), 1});
    }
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
                Error{ErrorCode::InvalidState, StringView("RHI.CommandStream"), StringView("command stream not initialized"), 1});
    }
    if (payloadSize != 0 && payload == nullptr) {
        ++m_failureCount;
        return Result<size_t>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.CommandStream"), StringView("null payload with nonzero size"), 2});
    }
    if (payloadSize > 4096u) {
        ++m_failureCount;
        return Result<size_t>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.CommandStream"), StringView("command payload too large"), 3});
    }
    const size_t stride = CommandRecordStride(payloadSize);
    void* block = nullptr;
    if (!m_arena.TryAllocate(stride, kCommandRecordAlignment, block)) {
        ++m_failureCount;
        return Result<size_t>::Failure(Error{ErrorCode::OutOfCapacity, StringView("RHI.CommandStream"),
                                             StringView("command arena does not have room for whole record"), 4});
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
    if (m_bytes.Data() == nullptr || m_offset + sizeof(CommandRecordHeader) > m_bytes.Size()) {
        return false;
    }
    CommandRecordHeader header;
    memcpy(&header, m_bytes.Data() + m_offset, sizeof(header));
    if (header.payloadSize > 4096u || sizeof(CommandRecordHeader) + header.payloadSize > m_bytes.Size() - m_offset) {
        return false;
    }
    const size_t stride = CommandRecordStride(header.payloadSize);
    if (m_offset + stride > m_bytes.Size()) {
        return false;
    }
    out.op = static_cast<CommandOp>(header.op);
    out.payload = m_bytes.Data() + m_offset + sizeof(CommandRecordHeader);
    out.payloadSize = header.payloadSize;
    out.byteOffset = m_offset;
    out.commandIndex = m_index;
    m_offset += stride;
    ++m_index;
    return true;
}

const char* CommandOpName(CommandOp op) noexcept {
    switch (op) {
        case CommandOp::BeginRenderPass: return "BeginRenderPass";
        case CommandOp::EndRenderPass: return "EndRenderPass";
        case CommandOp::SetPipeline: return "SetPipeline";
        case CommandOp::SetBindGroup: return "SetBindGroup";
        case CommandOp::SetVertexBuffer: return "SetVertexBuffer";
        case CommandOp::SetIndexBuffer: return "SetIndexBuffer";
        case CommandOp::SetViewport: return "SetViewport";
        case CommandOp::SetScissor: return "SetScissor";
        case CommandOp::Draw: return "Draw";
        case CommandOp::DrawIndexed: return "DrawIndexed";
        case CommandOp::CopyBufferToBuffer: return "CopyBufferToBuffer";
        case CommandOp::CopyBufferToTexture: return "CopyBufferToTexture";
    }
    return "Unknown";
}

} // namespace nova::rhi
