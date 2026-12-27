// Private D3D12 hardware Compute & single ExecuteIndirect implementation.
// Included only by d3d12_device.cpp. Zero STL containers (ADR-0012).
namespace {

[[nodiscard]] bool CheckComputeRangeU64(u64 cap, u64 off, u64 len) noexcept {
    return off <= cap && len <= cap - off;
}

[[nodiscard]] Result<void> ValidateComputeBinding(const D3D12ComputeBinding& b, const Native& n) noexcept {
    const u64 logicalCap = n.logicalBytes ? n.logicalBytes : n.bytes;
    if (b.byteOffset > logicalCap)
        return Fail("compute binding offset out of bounds", ErrorCode::OutOfCapacity);
    const u64 resolvedSize = b.byteSize == 0u ? (logicalCap - b.byteOffset) : b.byteSize;
    if (!CheckComputeRangeU64(logicalCap, b.byteOffset, resolvedSize) || resolvedSize == 0u)
        return Fail("compute binding range out of bounds", ErrorCode::OutOfCapacity);

    switch (b.kind) {
        case D3D12ComputeBinding::Kind::Cbv: {
            if ((b.byteOffset % 256u) != 0u)
                return Fail("CBV offset must be 256-byte aligned", ErrorCode::InvalidAlignment);
            const u64 aligned = Align(resolvedSize, 256u);
            if (aligned > 65536u || !CheckComputeRangeU64(n.bytes, b.byteOffset, aligned))
                return Fail("CBV size out of bounds", ErrorCode::OutOfCapacity);
            return Ok();
        }
        case D3D12ComputeBinding::Kind::RawSrv:
        case D3D12ComputeBinding::Kind::RawUav: {
            if ((b.byteOffset % 4u) != 0u || (resolvedSize % 4u) != 0u)
                return Fail("Raw view offset/size must be 4-byte aligned", ErrorCode::InvalidAlignment);
            return Ok();
        }
        case D3D12ComputeBinding::Kind::StructuredSrv:
        case D3D12ComputeBinding::Kind::StructuredUav: {
            if (b.structureByteStride == 0u || (b.byteOffset % b.structureByteStride) != 0u ||
                (resolvedSize % b.structureByteStride) != 0u)
                return Fail("Structured view stride/offset/size invalid", ErrorCode::InvalidAlignment);
            return Ok();
        }
    }
    return Fail("unknown compute binding kind", ErrorCode::InvalidArgument);
}

[[nodiscard]] Result<void> CreateComputeView(ID3D12Device* dev, const D3D12ComputeBinding& b, const Native& n,
                                             D3D12_CPU_DESCRIPTOR_HANDLE cpu) noexcept {
    auto valid = ValidateComputeBinding(b, n);
    if (valid.IsErr())
        return valid;
    const u64 logicalCap = n.logicalBytes ? n.logicalBytes : n.bytes;
    const u64 resolvedSize = b.byteSize == 0u ? (logicalCap - b.byteOffset) : b.byteSize;

    switch (b.kind) {
        case D3D12ComputeBinding::Kind::Cbv: {
            const u64 aligned = Align(resolvedSize, 256u);
            D3D12_CONSTANT_BUFFER_VIEW_DESC d{};
            d.BufferLocation = n.resource->GetGPUVirtualAddress() + b.byteOffset;
            d.SizeInBytes = static_cast<UINT>(aligned);
            dev->CreateConstantBufferView(&d, cpu);
            return Ok();
        }
        case D3D12ComputeBinding::Kind::RawSrv: {
            D3D12_SHADER_RESOURCE_VIEW_DESC d{};
            d.Format = DXGI_FORMAT_R32_TYPELESS;
            d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            d.Buffer.FirstElement = b.byteOffset / 4u;
            d.Buffer.NumElements = static_cast<UINT>(resolvedSize / 4u);
            d.Buffer.StructureByteStride = 0u;
            d.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
            dev->CreateShaderResourceView(n.resource, &d, cpu);
            return Ok();
        }
        case D3D12ComputeBinding::Kind::RawUav: {
            D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
            d.Format = DXGI_FORMAT_R32_TYPELESS;
            d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            d.Buffer.FirstElement = b.byteOffset / 4u;
            d.Buffer.NumElements = static_cast<UINT>(resolvedSize / 4u);
            d.Buffer.StructureByteStride = 0u;
            d.Buffer.CounterOffsetInBytes = 0u;
            d.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
            dev->CreateUnorderedAccessView(n.resource, nullptr, &d, cpu);
            return Ok();
        }
        case D3D12ComputeBinding::Kind::StructuredSrv: {
            D3D12_SHADER_RESOURCE_VIEW_DESC d{};
            d.Format = DXGI_FORMAT_UNKNOWN;
            d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            d.Buffer.FirstElement = b.byteOffset / b.structureByteStride;
            d.Buffer.NumElements = static_cast<UINT>(resolvedSize / b.structureByteStride);
            d.Buffer.StructureByteStride = b.structureByteStride;
            d.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE;
            dev->CreateShaderResourceView(n.resource, &d, cpu);
            return Ok();
        }
        case D3D12ComputeBinding::Kind::StructuredUav: {
            D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
            d.Format = DXGI_FORMAT_UNKNOWN;
            d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            d.Buffer.FirstElement = b.byteOffset / b.structureByteStride;
            d.Buffer.NumElements = static_cast<UINT>(resolvedSize / b.structureByteStride);
            d.Buffer.StructureByteStride = b.structureByteStride;
            d.Buffer.CounterOffsetInBytes = 0u;
            d.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_NONE;
            dev->CreateUnorderedAccessView(n.resource, nullptr, &d, cpu);
            return Ok();
        }
    }
    return Fail("unknown compute binding kind", ErrorCode::InvalidArgument);
}

[[nodiscard]] D3D12_DESCRIPTOR_RANGE_TYPE ComputeRangeType(D3D12ComputeBinding::Kind kind) noexcept {
    switch (kind) {
        case D3D12ComputeBinding::Kind::Cbv:
            return D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
        case D3D12ComputeBinding::Kind::RawSrv:
        case D3D12ComputeBinding::Kind::StructuredSrv:
            return D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        case D3D12ComputeBinding::Kind::RawUav:
        case D3D12ComputeBinding::Kind::StructuredUav:
            return D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    }
    return D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
}

[[nodiscard]] D3D12_RESOURCE_STATES ComputeTargetState(D3D12ComputeBinding::Kind kind) noexcept {
    switch (kind) {
        case D3D12ComputeBinding::Kind::Cbv:
            return D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
        case D3D12ComputeBinding::Kind::RawSrv:
        case D3D12ComputeBinding::Kind::StructuredSrv:
            return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        case D3D12ComputeBinding::Kind::RawUav:
        case D3D12ComputeBinding::Kind::StructuredUav:
            return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    }
    return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
}

constexpr u32 kInvalidComputeCacheSlot = UINT32_MAX;

[[nodiscard]] u64 HashMix64(u64 x) noexcept {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30u)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27u)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31u);
}

struct ComputeRootSigSlotKey {
    u8 rangeType = 0;
    u8 pad0 = 0;
    u8 pad1 = 0;
    u8 pad2 = 0;
    u32 shaderRegister = 0;
    u32 registerSpace = 0;
};

struct ComputeRootSigKey {
    u64 hash = 0;
    u32 deviceEpoch = 0;
    u32 bindingCount = 0;
    ComputeRootSigSlotKey slots[kRootSlots]{};

    [[nodiscard]] bool Equals(const ComputeRootSigKey& other) const noexcept {
        if (hash != other.hash || deviceEpoch != other.deviceEpoch || bindingCount != other.bindingCount)
            return false;
        for (u32 i = 0; i < bindingCount; ++i) {
            if (slots[i].rangeType != other.slots[i].rangeType ||
                slots[i].shaderRegister != other.slots[i].shaderRegister ||
                slots[i].registerSpace != other.slots[i].registerSpace)
                return false;
        }
        return true;
    }
};

struct DxilFingerprint {
    u64 hash0 = 0;
    u64 hash1 = 0;
    u64 byteSize = 0;
    u8 dxbcDigest[16]{};

    [[nodiscard]] bool Equals(const DxilFingerprint& other) const noexcept {
        return hash0 == other.hash0 && hash1 == other.hash1 && byteSize == other.byteSize &&
               memcmp(dxbcDigest, other.dxbcDigest, sizeof(dxbcDigest)) == 0;
    }
};

struct ComputePsoKey {
    u64 hash = 0;
    u32 deviceEpoch = 0;
    DxilFingerprint dxil{};
    ComputeRootSigKey rootSig{};

    [[nodiscard]] bool Equals(const ComputePsoKey& other) const noexcept {
        return hash == other.hash && deviceEpoch == other.deviceEpoch && dxil.Equals(other.dxil) &&
               rootSig.Equals(other.rootSig);
    }
};

[[nodiscard]] ComputeRootSigKey MakeComputeRootSigKey(Span<const D3D12ComputeBinding> bindings,
                                                      u32 deviceEpoch) noexcept {
    ComputeRootSigKey key{};
    key.deviceEpoch = deviceEpoch;
    key.bindingCount = static_cast<u32>(bindings.Size());
    u64 h = 0xCBF29CE484222325ull;
    h = HashMix64(h ^ static_cast<u64>(deviceEpoch));
    h = HashMix64(h ^ static_cast<u64>(key.bindingCount));
    for (u32 i = 0; i < key.bindingCount; ++i) {
        const auto& b = bindings[i];
        const u8 rt = static_cast<u8>(ComputeRangeType(b.kind));
        key.slots[i].rangeType = rt;
        key.slots[i].shaderRegister = b.shaderRegister;
        key.slots[i].registerSpace = b.registerSpace;
        const u64 packed = (static_cast<u64>(rt) << 56u) ^ (static_cast<u64>(b.registerSpace) << 32u) ^
                           static_cast<u64>(b.shaderRegister);
        h = HashMix64(h ^ packed);
    }
    key.hash = h;
    return key;
}

[[nodiscard]] DxilFingerprint HashDxilBytecode(Span<const u8> dxil) noexcept {
    DxilFingerprint fp{};
    fp.byteSize = static_cast<u64>(dxil.Size());
    if (dxil.Data() && dxil.Size() >= 20u) {
        memcpy(fp.dxbcDigest, dxil.Data() + 4u, sizeof(fp.dxbcDigest));
    }
    u64 h0 = 0xCBF29CE484222325ull ^ fp.byteSize;
    u64 h1 = 0x84222325CBF29CE4ull ^ (fp.byteSize * 0x9E3779B97F4A7C15ull);
    const u8* ptr = dxil.Data();
    size_t remaining = dxil.Size();
    while (remaining >= sizeof(u64)) {
        u64 w = 0;
        memcpy(&w, ptr, sizeof(w));
        h0 = (h0 ^ w) * 0x100000001B3ull;
        h1 = HashMix64(h1 ^ w);
        ptr += sizeof(u64);
        remaining -= sizeof(u64);
    }
    if (remaining > 0u) {
        u64 tail = 0;
        memcpy(&tail, ptr, remaining);
        tail ^= (static_cast<u64>(remaining) << 56u);
        h0 = (h0 ^ tail) * 0x100000001B3ull;
        h1 = HashMix64(h1 ^ tail);
    }
    fp.hash0 = HashMix64(h0);
    fp.hash1 = HashMix64(h1);
    return fp;
}

[[nodiscard]] ComputePsoKey MakeComputePsoKey(Span<const u8> dxil, const ComputeRootSigKey& rootSig,
                                              u32 deviceEpoch) noexcept {
    ComputePsoKey key{};
    key.deviceEpoch = deviceEpoch;
    key.dxil = HashDxilBytecode(dxil);
    key.rootSig = rootSig;
    u64 h = HashMix64(key.dxil.hash0 ^ rootSig.hash);
    h = HashMix64(h ^ key.dxil.hash1 ^ key.dxil.byteSize);
    h = HashMix64(h ^ static_cast<u64>(deviceEpoch));
    key.hash = h;
    return key;
}

} // namespace

struct D3D12Device::ComputeCache {
    static constexpr u32 kRootCap = D3D12Device::kComputeRootSigCacheCapacity;
    static constexpr u32 kPsoCap = D3D12Device::kComputePsoCacheCapacity;

    struct RootSigEntry {
        ComputeRootSigKey key{};
        ID3D12RootSignature* rootSig = nullptr;
        u64 lastUsedTick = 0;
        u64 lastUsedFence = 0;
        bool occupied = false;
    };

    struct PsoEntry {
        ComputePsoKey key{};
        ID3D12PipelineState* pso = nullptr;
        u64 lastUsedTick = 0;
        u64 lastUsedFence = 0;
        bool occupied = false;
    };

    u64 rootHashes[kRootCap]{};
    u64 psoHashes[kPsoCap]{};
    RootSigEntry rootSigs[kRootCap]{};
    PsoEntry psos[kPsoCap]{};
    u32 rootCount = 0;
    u32 psoCount = 0;
    u64 tick = 0;

    [[nodiscard]] u32 FindRootSig(const ComputeRootSigKey& key) const noexcept {
        for (u32 i = 0; i < kRootCap; ++i) {
            if (rootSigs[i].occupied && rootHashes[i] == key.hash && rootSigs[i].key.Equals(key))
                return i;
        }
        return kInvalidComputeCacheSlot;
    }

    [[nodiscard]] u32 FindPso(const ComputePsoKey& key) const noexcept {
        for (u32 i = 0; i < kPsoCap; ++i) {
            if (psos[i].occupied && psoHashes[i] == key.hash && psos[i].key.Equals(key))
                return i;
        }
        return kInvalidComputeCacheSlot;
    }

    void TouchRootSig(u32 idx) noexcept {
        if (idx < kRootCap && rootSigs[idx].occupied)
            rootSigs[idx].lastUsedTick = ++tick;
    }

    void TouchPso(u32 idx) noexcept {
        if (idx < kPsoCap && psos[idx].occupied)
            psos[idx].lastUsedTick = ++tick;
    }

    [[nodiscard]] u32 SelectRootSigSlot() const noexcept {
        u32 victim = 0u;
        u64 oldest = UINT64_MAX;
        for (u32 i = 0; i < kRootCap; ++i) {
            if (!rootSigs[i].occupied)
                return i;
            if (rootSigs[i].lastUsedTick < oldest) {
                oldest = rootSigs[i].lastUsedTick;
                victim = i;
            }
        }
        return victim;
    }

    [[nodiscard]] u32 SelectPsoSlot() const noexcept {
        u32 victim = 0u;
        u64 oldest = UINT64_MAX;
        for (u32 i = 0; i < kPsoCap; ++i) {
            if (!psos[i].occupied)
                return i;
            if (psos[i].lastUsedTick < oldest) {
                oldest = psos[i].lastUsedTick;
                victim = i;
            }
        }
        return victim;
    }

    [[nodiscard]] u32 InsertRootSig(D3D12Device::Impl& p, const ComputeRootSigKey& key,
                                    ID3D12RootSignature* rootSig) {
        const u32 slot = SelectRootSigSlot();
        if (rootSigs[slot].occupied) {
            const u64 fenceNeeded = rootSigs[slot].lastUsedFence;
            if (fenceNeeded > 0u && !p.owner.IsLost() && p.fence) {
                const u64 completed = p.fence->GetCompletedValue();
                if (completed == UINT64_MAX) {
                    p.owner.MarkDeviceLost(ErrorCode::DeviceLost);
                    return kInvalidComputeCacheSlot;
                }
                if (fenceNeeded > completed) {
                    auto w = p.Wait(fenceNeeded);
                    if (w.IsErr() || p.owner.IsLost())
                        return kInvalidComputeCacheSlot;
                }
            }
            if (p.owner.IsLost())
                return kInvalidComputeCacheSlot;
            if (rootSigs[slot].occupied) {
                Drop(rootSigs[slot].rootSig);
                rootSigs[slot] = {};
                rootHashes[slot] = 0u;
                --rootCount;
                ++p.log.computeRootSigCacheEvictions;
            }
        }
        rootSig->AddRef();
        rootSigs[slot].key = key;
        rootSigs[slot].rootSig = rootSig;
        rootSigs[slot].lastUsedTick = ++tick;
        rootSigs[slot].lastUsedFence = 0u;
        rootSigs[slot].occupied = true;
        rootHashes[slot] = key.hash;
        ++rootCount;
        p.log.computeRootSigCacheEntries = rootCount;
        return slot;
    }

    [[nodiscard]] u32 InsertPso(D3D12Device::Impl& p, const ComputePsoKey& key, ID3D12PipelineState* pso) {
        const u32 slot = SelectPsoSlot();
        if (psos[slot].occupied) {
            const u64 fenceNeeded = psos[slot].lastUsedFence;
            if (fenceNeeded > 0u && !p.owner.IsLost() && p.fence) {
                const u64 completed = p.fence->GetCompletedValue();
                if (completed == UINT64_MAX) {
                    p.owner.MarkDeviceLost(ErrorCode::DeviceLost);
                    return kInvalidComputeCacheSlot;
                }
                if (fenceNeeded > completed) {
                    auto w = p.Wait(fenceNeeded);
                    if (w.IsErr() || p.owner.IsLost())
                        return kInvalidComputeCacheSlot;
                }
            }
            if (p.owner.IsLost())
                return kInvalidComputeCacheSlot;
            if (psos[slot].occupied) {
                Drop(psos[slot].pso);
                psos[slot] = {};
                psoHashes[slot] = 0u;
                --psoCount;
                ++p.log.computePsoCacheEvictions;
            }
        }
        pso->AddRef();
        psos[slot].key = key;
        psos[slot].pso = pso;
        psos[slot].lastUsedTick = ++tick;
        psos[slot].lastUsedFence = 0u;
        psos[slot].occupied = true;
        psoHashes[slot] = key.hash;
        ++psoCount;
        p.log.computePsoCacheEntries = psoCount;
        return slot;
    }

    void Flush(D3D12Diagnostics& log) noexcept {
        const bool hadEntries = (rootCount > 0u || psoCount > 0u);
        for (u32 i = 0; i < kPsoCap; ++i) {
            Drop(psos[i].pso);
            psos[i] = {};
            psoHashes[i] = 0u;
        }
        for (u32 i = 0; i < kRootCap; ++i) {
            Drop(rootSigs[i].rootSig);
            rootSigs[i] = {};
            rootHashes[i] = 0u;
        }
        rootCount = 0u;
        psoCount = 0u;
        log.computeRootSigCacheEntries = 0u;
        log.computePsoCacheEntries = 0u;
        if (hadEntries)
            ++log.computeCacheFlushes;
    }
};

void D3D12Device::FlushComputeCache() noexcept {
    if (!m_computeCache || !m_impl)
        return;
    m_computeCache->Flush(m_impl->log);
}

void D3D12Device::DestroyComputeCache() noexcept {
    if (!m_computeCache)
        return;
    if (m_impl) {
        m_computeCache->Flush(m_impl->log);
    } else {
        for (u32 i = 0; i < ComputeCache::kPsoCap; ++i)
            Drop(m_computeCache->psos[i].pso);
        for (u32 i = 0; i < ComputeCache::kRootCap; ++i)
            Drop(m_computeCache->rootSigs[i].rootSig);
    }
    m_computeCache->~ComputeCache();
    m_allocator.DeallocateRaw(m_computeCache, sizeof(ComputeCache), alignof(ComputeCache));
    m_computeCache = nullptr;
}

Result<void> D3D12Device::ExecuteComputePasses(Span<const D3D12ComputePassDesc> passes) {
    auto ready = EnsureOperational();
    if (ready.IsErr())
        return ready;
    if (passes.IsEmpty() || passes.Size() > kMaxComputePasses) {
        return Fail("compute pass count must be 1..32", ErrorCode::InvalidArgument);
    }

    auto& p = *m_impl;
    for (auto& obj : p.objects) {
        if (!obj.resource)
            continue;
        obj.pendingUpload = obj.copied = false;
        obj.candidateWrite = obj.gpuWritten;
        obj.candidate = obj.state;
    }

    // Phase 1: Preflight all passes, validate DXIL & buffer handles, compute upload arena bytes.
    u64 uploadBytes = 0;
    u32 totalDescriptors = 0;
    for (size_t pi = 0; pi < passes.Size(); ++pi) {
        const auto& pass = passes[pi];
        const char* dxilReason = "compute pass requires valid DXIL bytecode";
        if (!ValidateDxilContainer(pass.dxilBytecode, ShaderStage::Compute, dxilReason))
            return Fail(dxilReason, ErrorCode::InvalidArgument, static_cast<u32>(pi));
        if (pass.groupCountX == 0u || pass.groupCountY == 0u || pass.groupCountZ == 0u ||
            pass.groupCountX > D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION ||
            pass.groupCountY > D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION ||
            pass.groupCountZ > D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION)
            return Fail("compute dispatch group counts out of range", ErrorCode::InvalidArgument,
                        static_cast<u32>(pi));
        if (pass.bindings.Size() > kRootSlots)
            return Fail("compute binding count exceeds root slot budget", ErrorCode::OutOfCapacity,
                        static_cast<u32>(pi));
        totalDescriptors += static_cast<u32>(pass.bindings.Size());
        for (size_t bi = 0; bi < pass.bindings.Size(); ++bi) {
            const auto& b = pass.bindings[bi];
            auto bDesc = GetBufferDesc(b.buffer);
            if (bDesc.IsErr())
                return Result<void>::Failure(bDesc.GetError());
            const bool isUav = b.kind == D3D12ComputeBinding::Kind::RawUav ||
                               b.kind == D3D12ComputeBinding::Kind::StructuredUav;
            if (isUav && !HasUsage(bDesc.Value().usage, BufferUsage::Storage))
                return Fail("UAV binding requires BufferUsage::Storage", ErrorCode::InvalidState,
                            static_cast<u32>(bi));
            auto* n = p.Find(ResourceKind::Buffer, b.buffer.value);
            if (!n || !n->resource)
                return Fail("missing native D3D12 compute buffer", ErrorCode::InvalidHandle, static_cast<u32>(bi));
            auto bindingCheck = ValidateComputeBinding(b, *n);
            if (bindingCheck.IsErr())
                return bindingCheck;
            if (n->modified && !n->pendingUpload) {
                uploadBytes += Align(n->modified, 512u);
                n->pendingUpload = true;
            }
        }
    }
    if (totalDescriptors > kResources)
        return Fail("compute descriptor budget exceeded", ErrorCode::OutOfCapacity);

    // Phase 2: Acquire cached (or build and cache) compute root signatures & compute PSOs before resetting command list.
    if (!m_computeCache) {
        void* mem = m_allocator.AllocateRaw(sizeof(ComputeCache), alignof(ComputeCache));
        if (!mem)
            return Fail("compute cache allocation", ErrorCode::OutOfMemory);
        m_computeCache = new (mem) ComputeCache{};
    }

    ID3D12RootSignature* rootSigs[kMaxComputePasses]{};
    ID3D12PipelineState* psos[kMaxComputePasses]{};
    u32 rootSigSlots[kMaxComputePasses]{};
    u32 psoSlots[kMaxComputePasses]{};
    for (size_t i = 0; i < passes.Size(); ++i) {
        rootSigSlots[i] = kInvalidComputeCacheSlot;
        psoSlots[i] = kInvalidComputeCacheSlot;
    }
    auto cleanupPipelines = [&]() {
        for (size_t i = 0; i < passes.Size(); ++i) {
            Drop(psos[i]);
            Drop(rootSigs[i]);
        }
    };

    const u32 deviceEpoch = GetEpoch();
    auto& cache = *m_computeCache;
    for (size_t pi = 0; pi < passes.Size(); ++pi) {
        const auto& pass = passes[pi];
        const ComputeRootSigKey rsKey = MakeComputeRootSigKey(pass.bindings, deviceEpoch);
        u32 rsIdx = cache.FindRootSig(rsKey);
        const bool rsHit = (rsIdx != kInvalidComputeCacheSlot);
        if (rsHit) {
            rootSigs[pi] = cache.rootSigs[rsIdx].rootSig;
            rootSigs[pi]->AddRef();
        } else {
            D3D12_ROOT_PARAMETER params[kRootSlots]{};
            D3D12_DESCRIPTOR_RANGE ranges[kRootSlots]{};
            for (size_t bi = 0; bi < pass.bindings.Size(); ++bi) {
                const auto& b = pass.bindings[bi];
                ranges[bi] = {ComputeRangeType(b.kind), 1u, b.shaderRegister, b.registerSpace, 0u};
                params[bi].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[bi].DescriptorTable = {1u, &ranges[bi]};
                params[bi].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            }
            D3D12_ROOT_SIGNATURE_DESC rsDesc{static_cast<UINT>(pass.bindings.Size()),
                                             pass.bindings.IsEmpty() ? nullptr : params, 0u, nullptr,
                                             D3D12_ROOT_SIGNATURE_FLAG_NONE};
            ID3DBlob* blob = nullptr;
            ID3DBlob* errBlob = nullptr;
            HRESULT hr = D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errBlob);
            Drop(errBlob);
            if (SUCCEEDED(hr))
                hr = p.dev->CreateRootSignature(0u, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                IID_PPV_ARGS(&rootSigs[pi]));
            Drop(blob);
            if (FAILED(hr)) {
                cleanupPipelines();
                return p.Status(hr, "CreateRootSignature(Compute)");
            }
        }

        const ComputePsoKey psoKey = MakeComputePsoKey(pass.dxilBytecode, rsKey, deviceEpoch);
        u32 psoIdx = cache.FindPso(psoKey);
        const bool psoHit = (psoIdx != kInvalidComputeCacheSlot);
        if (psoHit) {
            psos[pi] = cache.psos[psoIdx].pso;
            psos[pi]->AddRef();
        } else {
            D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
            psoDesc.pRootSignature = rootSigs[pi];
            psoDesc.CS = {pass.dxilBytecode.Data(), pass.dxilBytecode.Size()};
            const HRESULT hr = p.dev->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&psos[pi]));
            if (FAILED(hr)) {
                cleanupPipelines();
                return p.Status(hr, "CreateComputePipelineState");
            }
        }

        // Commit to bounded caches only after both RootSignature and Compute PSO succeeded.
        if (rsHit) {
            cache.TouchRootSig(rsIdx);
            ++p.log.computeRootSigCacheHits;
            rootSigSlots[pi] = rsIdx;
        } else {
            const u32 insertedRs = cache.InsertRootSig(p, rsKey, rootSigs[pi]);
            if (IsLost()) {
                cleanupPipelines();
                return Fail("device removed", ErrorCode::DeviceLost);
            }
            ++p.log.computeRootSigCacheMisses;
            rootSigSlots[pi] = insertedRs;
        }

        if (psoHit) {
            cache.TouchPso(psoIdx);
            ++p.log.computePsoCacheHits;
            psoSlots[pi] = psoIdx;
        } else {
            const u32 insertedPso = cache.InsertPso(p, psoKey, psos[pi]);
            if (IsLost()) {
                cleanupPipelines();
                return Fail("device removed", ErrorCode::DeviceLost);
            }
            ++p.log.computePsoCacheMisses;
            psoSlots[pi] = insertedPso;
        }
    }

    // Phase 3: Record uploads, compute dispatches, and explicit D3D12 UAV barriers.
    auto& f = p.frames[p.serial % kFrames];
    auto r = p.Begin(f, uploadBytes);
    if (r.IsErr()) {
        cleanupPipelines();
        return r;
    }

    for (size_t pi = 0; pi < passes.Size(); ++pi) {
        for (size_t bi = 0; bi < passes[pi].bindings.Size(); ++bi) {
            auto* n = p.Find(ResourceKind::Buffer, passes[pi].bindings[bi].buffer.value);
            if (!n || !n->pendingUpload || n->copied)
                continue;
            n->copied = true;
            memcpy(f.mapped + f.cursor, n->shadow, n->modified);
            p.Transition(f, *n, D3D12_RESOURCE_STATE_COPY_DEST);
            f.list->CopyBufferRegion(n->resource, 0u, f.staging, f.cursor, n->modified);
            f.cursor += Align(n->modified, 512u);
        }
    }

    for (size_t pi = 0; pi < passes.Size(); ++pi) {
        const auto& pass = passes[pi];
        f.list->SetPipelineState(psos[pi]);
        f.list->SetComputeRootSignature(rootSigs[pi]);

        D3D12_RESOURCE_BARRIER uavBarriers[kRootSlots]{};
        u32 uavBarrierCount = 0u;
        for (size_t bi = 0; bi < pass.bindings.Size(); ++bi) {
            const auto& b = pass.bindings[bi];
            auto* n = p.Find(ResourceKind::Buffer, b.buffer.value);
            p.Transition(f, *n, ComputeTargetState(b.kind));
            const u32 slot = f.views.next++;
            auto viewRes = CreateComputeView(p.dev, b, *n, f.views.Cpu(slot));
            if (viewRes.IsErr()) {
                (void)f.list->Close();
                cleanupPipelines();
                return viewRes;
            }
            f.list->SetComputeRootDescriptorTable(static_cast<UINT>(bi), f.views.Gpu(slot));
            const bool isUav = b.kind == D3D12ComputeBinding::Kind::RawUav ||
                               b.kind == D3D12ComputeBinding::Kind::StructuredUav;
            if (isUav) {
                n->candidateWrite = true;
                if (pass.emitUavBarriersAfter && uavBarrierCount < kRootSlots) {
                    uavBarriers[uavBarrierCount].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                    uavBarriers[uavBarrierCount].Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
                    uavBarriers[uavBarrierCount].UAV.pResource = n->resource;
                    ++uavBarrierCount;
                }
            }
        }

        f.list->Dispatch(pass.groupCountX, pass.groupCountY, pass.groupCountZ);
        if (uavBarrierCount > 0u) {
            f.list->ResourceBarrier(uavBarrierCount, uavBarriers);
        }
    }

    const u64 before = p.serial;
    r = p.Send(f, 0u);
    if (r.IsOk() && m_computeCache && !IsLost()) {
        for (size_t pi = 0; pi < passes.Size(); ++pi) {
            const u32 rsSlot = rootSigSlots[pi];
            if (rsSlot != kInvalidComputeCacheSlot && m_computeCache->rootSigs[rsSlot].occupied &&
                m_computeCache->rootSigs[rsSlot].rootSig == rootSigs[pi]) {
                m_computeCache->rootSigs[rsSlot].lastUsedFence = f.fence;
            }
            const u32 psoSlot = psoSlots[pi];
            if (psoSlot != kInvalidComputeCacheSlot && m_computeCache->psos[psoSlot].occupied &&
                m_computeCache->psos[psoSlot].pso == psos[pi]) {
                m_computeCache->psos[psoSlot].lastUsedFence = f.fence;
            }
        }
    }
    if (r.IsOk())
        r = p.Wait(f.fence);

    if (r.IsErr() && p.serial != before) {
        // Loss invalidates the cache immediately. The command list also
        // needs its own references until terminal queue completion.
        for (size_t pi = 0; pi < passes.Size(); ++pi) {
            p.heldPipelines[pi] = psos[pi];
            p.heldRoots[pi] = rootSigs[pi];
        }
        if (!IsLost()) {
            MarkDeviceLost(ErrorCode::DeviceLost);
        }
        return r;
    }
    cleanupPipelines();
    if (r.IsErr()) {
        return r;
    }

    for (auto& n : p.objects) {
        if (!n.resource)
            continue;
        if (n.copied || n.candidateWrite)
            n.modified = 0u;
        n.gpuWritten = n.candidateWrite;
        // D3D12 buffers decay to COMMON upon ExecuteCommandLists completion.
        n.state = n.kind == ResourceKind::Buffer ? D3D12_RESOURCE_STATE_COMMON : n.candidate;
    }
    return Ok();
}

Result<void> D3D12Device::ReadbackBuffer(BufferHandle source, u64 offset, Span<u8> outBytes) {
    auto ready = EnsureOperational();
    if (ready.IsErr())
        return ready;
    auto bDesc = GetBufferDesc(source);
    if (bDesc.IsErr())
        return Result<void>::Failure(bDesc.GetError());
    if (!HasUsage(bDesc.Value().usage, BufferUsage::CopySrc))
        return Fail("ReadbackBuffer requires BufferUsage::CopySrc", ErrorCode::InvalidState);
    if (!outBytes.Data() || outBytes.Size() == 0u ||
        !CheckComputeRangeU64(bDesc.Value().size, offset, outBytes.Size()))
        return Fail("ReadbackBuffer range invalid or out of bounds", ErrorCode::OutOfCapacity);

    auto& p = *m_impl;
    auto* n = p.Find(ResourceKind::Buffer, source.value);
    if (!n || !n->resource)
        return Fail("missing native D3D12 readback source buffer", ErrorCode::InvalidHandle);

    D3D12_HEAP_PROPERTIES rbProps{};
    rbProps.Type = D3D12_HEAP_TYPE_READBACK;
    const D3D12_RESOURCE_DESC rbDesc = BufferResource(Align(outBytes.Size(), 256u));
    ID3D12Resource* rbResource = nullptr;
    HRESULT hr = p.dev->CreateCommittedResource(&rbProps, D3D12_HEAP_FLAG_NONE, &rbDesc,
                                                D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&rbResource));
    if (FAILED(hr))
        return p.Status(hr, "CreateCommittedResource(ReadbackBuffer)");

    auto& f = p.frames[p.serial % kFrames];
    const u64 uploadBytes = n->modified ? Align(n->modified, 512u) : 0u;
    auto r = p.Begin(f, uploadBytes);
    if (r.IsOk()) {
        n->candidate = n->state;
        if (n->modified) {
            memcpy(f.mapped + f.cursor, n->shadow, n->modified);
            p.Transition(f, *n, D3D12_RESOURCE_STATE_COPY_DEST);
            f.list->CopyBufferRegion(n->resource, 0u, f.staging, f.cursor, n->modified);
            f.cursor += Align(n->modified, 512u);
        }
        p.Transition(f, *n, D3D12_RESOURCE_STATE_COPY_SOURCE);
        f.list->CopyBufferRegion(rbResource, 0u, n->resource, offset, outBytes.Size());
        r = p.SendReadback(f, rbResource);
    }
    if (r.IsOk()) {
        n->modified = 0u;
        n->state = D3D12_RESOURCE_STATE_COMMON;
        void* mapped = nullptr;
        D3D12_RANGE readRange{0u, outBytes.Size()};
        r = p.Status(rbResource->Map(0u, &readRange, &mapped), "Map(ReadbackBuffer)");
        if (r.IsOk()) {
            memcpy(outBytes.Data(), mapped, outBytes.Size());
            D3D12_RANGE emptyWritten{0u, 0u};
            rbResource->Unmap(0u, &emptyWritten);
        }
    }
    Drop(rbResource);
    return r;
}

Result<void> D3D12Device::ExecuteSingleIndirectOrDirectDraw(const D3D12IndirectDrawDesc& desc) {
    auto ready = EnsureOperational();
    if (ready.IsErr())
        return ready;
    auto& p = *m_impl;
    if (!desc.useDirectDrawInstead && !p.drawIndexedSignature)
        return Fail("D3D12 single ExecuteIndirect command signature unavailable", ErrorCode::UnsupportedPlatform);
    if (desc.targetWidth == 0u || desc.targetHeight == 0u)
        return Fail("invalid render target dimensions", ErrorCode::InvalidArgument);
    const auto texture = GetTextureViewTexture(desc.colorTarget);
    if (!texture)
        return Result<void>::Failure(texture.GetError());
    ErrorCode targetError{};
    auto* target = m_textures.Find(texture.Value(), targetError);
    if (!target)
        return Fail("invalid draw texture", targetError);
    if (!HasUsage(target->desc.usage, TextureUsage::ColorAttachment) ||
        desc.targetWidth != target->desc.extent.width || desc.targetHeight != target->desc.extent.height)
        return Fail("draw requires a matching color attachment", ErrorCode::InvalidArgument);
    // Reserve before touching the GPU. A completed full-target clear can now
    // publish its coverage without allocating on the commit path.
    if (!target->writtenRegions.Reserve(1u))
        return Fail("draw texture validity unavailable", ErrorCode::OutOfMemory);
    if (desc.graphicsBindings.Size() > kRootSlots || desc.graphicsBindings.Size() > kResources)
        return Fail("graphics binding count exceeds descriptor/root capacity", ErrorCode::OutOfCapacity);

    auto psoInfo = GetRenderPipelineInfo(desc.pipeline);
    if (psoInfo.IsErr())
        return Result<void>::Failure(psoInfo.GetError());
    auto* psoNative = p.Find(ResourceKind::RenderPipeline, desc.pipeline.value);
    auto* rootNative = p.Find(ResourceKind::PipelineLayout, psoInfo.Value()->layout.value);
    auto* rtNative = p.View(desc.colorTarget);
    auto* vbNative = p.Find(ResourceKind::Buffer, desc.vertexBuffer.value);
    auto* ibNative = p.Find(ResourceKind::Buffer, desc.indexBuffer.value);
    if (!psoNative || !psoNative->pso || !rootNative || !rootNative->root || !rtNative || !rtNative->resource ||
        !vbNative || !vbNative->resource || !ibNative || !ibNative->resource)
        return Fail("invalid pipeline, target, vertex, or index buffer", ErrorCode::InvalidHandle);

    Native* indNative = nullptr;
    if (!desc.useDirectDrawInstead) {
        auto indDesc = GetBufferDesc(desc.indirectBuffer);
        if (indDesc.IsErr())
            return Result<void>::Failure(indDesc.GetError());
        if (!HasUsage(indDesc.Value().usage, BufferUsage::Indirect))
            return Fail("indirect buffer lacks BufferUsage::Indirect", ErrorCode::InvalidState);
        if ((desc.indirectOffset % 4u) != 0u || !CheckComputeRangeU64(indDesc.Value().size, desc.indirectOffset, 20u))
            return Fail("indirect argument offset misaligned or out of range", ErrorCode::OutOfCapacity);
        indNative = p.Find(ResourceKind::Buffer, desc.indirectBuffer.value);
        if (!indNative || !indNative->resource)
            return Fail("missing native indirect buffer", ErrorCode::InvalidHandle);
    }

    for (auto& obj : p.objects) {
        if (!obj.resource)
            continue;
        obj.pendingUpload = obj.copied = false;
        obj.candidate = obj.state;
    }

    u64 uploadBytes = 0;
    auto markUpload = [&](Native* n) {
        if (n && n->modified && !n->pendingUpload) {
            uploadBytes += Align(n->modified, 512u);
            n->pendingUpload = true;
        }
    };
    markUpload(vbNative);
    markUpload(ibNative);
    markUpload(indNative);
    for (size_t i = 0; i < desc.graphicsBindings.Size(); ++i) {
        auto* n = p.Find(ResourceKind::Buffer, desc.graphicsBindings[i].buffer.value);
        if (!n || !n->resource)
            return Fail("missing graphics SRV/CBV buffer", ErrorCode::InvalidHandle);
        auto bindingCheck = ValidateComputeBinding(desc.graphicsBindings[i], *n);
        if (bindingCheck.IsErr())
            return bindingCheck;
        markUpload(n);
    }

    auto& f = p.frames[p.serial % kFrames];
    auto r = p.Begin(f, uploadBytes);
    if (r.IsErr())
        return r;

    auto flushUpload = [&](Native* n) {
        if (!n || !n->pendingUpload || n->copied)
            return;
        n->copied = true;
        memcpy(f.mapped + f.cursor, n->shadow, n->modified);
        p.Transition(f, *n, D3D12_RESOURCE_STATE_COPY_DEST);
        f.list->CopyBufferRegion(n->resource, 0u, f.staging, f.cursor, n->modified);
        f.cursor += Align(n->modified, 512u);
    };
    flushUpload(vbNative);
    flushUpload(ibNative);
    flushUpload(indNative);
    for (size_t i = 0; i < desc.graphicsBindings.Size(); ++i) {
        flushUpload(p.Find(ResourceKind::Buffer, desc.graphicsBindings[i].buffer.value));
    }

    p.Transition(f, *rtNative, D3D12_RESOURCE_STATE_RENDER_TARGET);
    p.Transition(f, *vbNative, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
    p.Transition(f, *ibNative, D3D12_RESOURCE_STATE_INDEX_BUFFER);
    if (indNative)
        p.Transition(f, *indNative, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);

    const auto rtSlot = static_cast<u32>(rtNative - p.objects);
    const auto rtvHandle = p.rtv.Cpu(rtSlot);
    const float clearColor[4]{0.0f, 0.0f, 0.0f, desc.transparentClear ? 0.0f : 1.0f};
    f.ClearTarget(*rtNative, rtvHandle, clearColor);
    f.list->OMSetRenderTargets(1u, &rtvHandle, FALSE, nullptr);

    const D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(desc.targetWidth), static_cast<float>(desc.targetHeight),
                            0.0f, 1.0f};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(desc.targetWidth), static_cast<LONG>(desc.targetHeight)};
    f.list->RSSetViewports(1u, &vp);
    f.list->RSSetScissorRects(1u, &scissor);
    f.list->SetPipelineState(psoNative->pso);
    f.list->SetGraphicsRootSignature(rootNative->root);
    f.list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    for (size_t i = 0; i < desc.graphicsBindings.Size(); ++i) {
        const auto& gb = desc.graphicsBindings[i];
        auto* n = p.Find(ResourceKind::Buffer, gb.buffer.value);
        const D3D12_RESOURCE_STATES st =
                gb.kind == D3D12ComputeBinding::Kind::Cbv
                        ? D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER
                        : (D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        p.Transition(f, *n, st);
        const u32 slot = f.views.next++;
        auto vr = CreateComputeView(p.dev, gb, *n, f.views.Cpu(slot));
        if (vr.IsErr()) {
            (void)f.list->Close();
            return vr;
        }
        f.list->SetGraphicsRootDescriptorTable(static_cast<UINT>(i), f.views.Gpu(slot));
    }

    const D3D12_VERTEX_BUFFER_VIEW vbv{vbNative->resource->GetGPUVirtualAddress(), static_cast<UINT>(vbNative->bytes),
                                       desc.vertexStride};
    const D3D12_INDEX_BUFFER_VIEW ibv{ibNative->resource->GetGPUVirtualAddress(), static_cast<UINT>(ibNative->bytes),
                                      desc.indexFormat == IndexFormat::Uint32 ? DXGI_FORMAT_R32_UINT
                                                                              : DXGI_FORMAT_R16_UINT};
    f.list->IASetVertexBuffers(0u, 1u, &vbv);
    f.list->IASetIndexBuffer(&ibv);

    if (desc.useDirectDrawInstead) {
        f.list->DrawIndexedInstanced(desc.directIndexCount, desc.directInstanceCount, 0u, 0, 0u);
    } else {
        f.list->ExecuteIndirect(p.drawIndexedSignature, 1u, indNative->resource, desc.indirectOffset, nullptr, 0u);
    }

    const u64 before = p.serial;
    r = p.Send(f, 0u);
    if (r.IsOk()) {
        r = p.Wait(f.fence);
    }
    if (r.IsErr()) {
        // Direct draws publish no ordinary submission ticket. Retiring
        // the source buffers now could race the GPU.
        if (p.serial != before && !IsLost()) {
            MarkDeviceLost(ErrorCode::DeviceLost);
        }
        return r;
    }

    for (auto& obj : p.objects) {
        if (!obj.resource)
            continue;
        if (obj.copied)
            obj.modified = 0u;
        obj.state = obj.kind == ResourceKind::Buffer ? D3D12_RESOURCE_STATE_COMMON : obj.candidate;
    }
    // This backend supports one mip and one array layer. ClearRenderTargetView
    // covered the whole attachment and the queue fence above has completed.
    target->contentsInvalidated = false;
    RecordCommittedTextureWrite(texture.Value(), 0u, 0u, TextureAspect::Color, {},
                                {desc.targetWidth, desc.targetHeight, 1u});
    return Ok();
}
