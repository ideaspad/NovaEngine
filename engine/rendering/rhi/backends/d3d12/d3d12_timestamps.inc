// Included by d3d12_commands.inc. One query pair per direct queue frame slot.
// All methods run on the device owner thread. No waits or callbacks to upper layers.
namespace {
constexpr u64 kTimestampPairBytes = 2u * sizeof(u64);

bool EnsureTimestamps(ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12QueryHeap*& heap,
                      ID3D12Resource*& readback, u64& frequency) noexcept {
    if (FAILED(queue->GetTimestampFrequency(&frequency)) || !frequency) {
        return false;
    }
    const D3D12_QUERY_HEAP_DESC queries{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2u * kFrames, 0u};
    if (FAILED(device->CreateQueryHeap(&queries, IID_PPV_ARGS(&heap)))) {
        return false;
    }
    D3D12_HEAP_PROPERTIES properties{};
    properties.Type = D3D12_HEAP_TYPE_READBACK;
    properties.CreationNodeMask = properties.VisibleNodeMask = 1u;
    const auto desc = BufferResource(kFrames * kTimestampPairBytes);
    if (FAILED(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc,
                                               D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))) {
        Drop(heap);
        return false;
    }
    return true;
}
} // namespace

D3D12Device::TimestampStatus D3D12Device::PollTimestamps(SubmissionToken token, u64& begin, u64& end,
                                                        u64& frequency) const noexcept {
    begin = end = frequency = 0;
    if (!m_impl || IsLost()) {
        return TimestampStatus::Lost;
    }
    if (!token.IsValid() || token.epoch != GetEpoch()) {
        return TimestampStatus::Expired;
    }
    const auto& p = *m_impl;
    if (!p.timestampReadback || !p.timestampHeap || !p.timestampFrequency) {
        return TimestampStatus::Unsupported;
    }
    for (u32 i = 0; i < kFrames; ++i) {
        const auto& frame = p.frames[i];
        if (frame.timedToken != token) {
            continue;
        }
        const u64 complete = p.fence->GetCompletedValue();
        if (complete == UINT64_MAX) {
            return TimestampStatus::Lost;
        }
        if (complete < frame.fence) {
            return TimestampStatus::Pending;
        }
        const D3D12_RANGE range{i * kTimestampPairBytes, (i + 1u) * kTimestampPairBytes};
        void* base = nullptr;
        if (FAILED(p.timestampReadback->Map(0, &range, &base))) {
            return TimestampStatus::Expired;
        }
        u64 values[2]{};
        memcpy(values, static_cast<const u8*>(base) + range.Begin, sizeof(values));
        const D3D12_RANGE noWrite{};
        p.timestampReadback->Unmap(0, &noWrite);
        begin = values[0];
        end = values[1];
        frequency = p.timestampFrequency;
        return TimestampStatus::Ready;
    }
    return TimestampStatus::Expired;
}
