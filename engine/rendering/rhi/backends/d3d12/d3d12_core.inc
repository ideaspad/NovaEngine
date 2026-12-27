// Private implementation, included only by d3d12_device.cpp.
D3D12Device::D3D12Device(AllocatorContext allocator) noexcept
    : DeviceBase(allocator, {BackendType::D3D12, DeviceTier::Tier1}, {}) {
    m_ready = m_initialized;
    m_initialized = false;
}
Result<void> D3D12Device::Open(D3D12Surface& surface, D3D12Diagnostics& diagnostics, bool validation) {
    if (!m_ready || m_impl || surface.State() == SurfaceState::Lost)
        return Fail("invalid D3D12 startup");
    void* mem = m_allocator.AllocateRaw(sizeof(Impl), alignof(Impl));
    if (!mem)
        return Fail("device allocation", ErrorCode::OutOfMemory);
    CollectQueues();
    diagnostics = {};
    m_impl = new (mem) Impl{*this, surface, diagnostics};
    m_impl->reserve = RetiredQueue::Reserve();
    if (!m_impl->reserve) {
        return Fail("terminal queue storage", ErrorCode::OutOfMemory);
    }
    auto r = m_impl->Init(validation);
    m_initialized = r.IsOk();
    return r;
}
ShaderCacheIdentity D3D12Device::GetShaderCacheIdentity() const noexcept {
    if (!m_impl || !m_initialized || IsLost() || !m_impl->cacheVendorId || !m_impl->cacheDeviceId)
        return {};
    return {m_impl->cacheVendorId, m_impl->cacheDeviceId, StringView(m_impl->cacheDriverVersion)};
}
void D3D12Device::Impl::KeepUnfinished(u64 marker) noexcept {
    auto* record = reserve;
    reserve = nullptr;
    record->serial = serial;
    record->marker = marker;
    record->device = dev;
    dev = nullptr;
    record->queue = queue;
    queue = nullptr;
    record->fence = fence;
    fence = nullptr;
    record->event = event;
    event = nullptr;
    for (auto& slot : frames) {
        record->Take(slot.passList);
        record->Take(slot.list);
        record->Take(slot.allocator);
        record->Take(slot.views.heap);
        record->Take(slot.samplers.heap);
        record->Take(slot.staging);
    }
    for (auto& obj : objects) {
        record->Take(obj.resource);
        record->Take(obj.pso);
        record->Take(obj.root);
    }
    for (auto& block : blocks) {
        record->Take(block.heap);
    }
    for (u32 i = 0; i < kMaxComputePasses; ++i) {
        record->Take(heldPipelines[i]);
        record->Take(heldRoots[i]);
    }
    record->Take(heldReadback);
    record->Take(chain);
    record->Take(drawIndexedSignature);
    record->Take(dsv.heap);
    record->Take(rtv.heap);
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    record->Take(timestampReadback);
    record->Take(timestampHeap);
#endif
    // This owner did not drain. Do not report a clean shutdown or run a
    // live-object audit against work still owned by the queue.
    ++log.errors;
    log.liveAuditComplete = false;
    KeepQueue(record);
}
D3D12Device::~D3D12Device() {
    if (!m_impl) {
        DestroyComputeCache();
        return;
    }
    auto& p = *m_impl;
    CollectQueues();
    if (m_initialized && p.serial && m_shutdown != ShutdownFence::Drained &&
        (p.closing || IsLost() || WaitIdle().IsErr())) {
        // Legacy direct owners may leave scope after WaitIdle fails. Do not
        // alter a terminal marker already issued by an asynchronous host.
        u64 marker = m_shutdown == ShutdownFence::Pending ? p.serial : 0;
        bool finished = PollShutdown(marker);
        if (!finished && marker && SUCCEEDED(p.fence->SetEventOnCompletion(marker, p.event))) {
            // The event can still be signaled by an earlier wait. Only a
            // subsequent fence observation or device removal is conclusive.
            (void)WaitForSingleObject(p.event, 10000);
        }
        if (!finished && !PollShutdown(marker)) {
            if (!IsLost()) {
                MarkDeviceLost(ErrorCode::DeviceLost);
            }
            p.KeepUnfinished(marker);
        }
    }
    EnqueueAllDeferredForTeardown();
    DestroyComputeCache();
    for (auto& f : p.frames) {
        Drop(f.passList);
        Drop(f.list);
        Drop(f.allocator);
        Drop(f.views.heap);
        Drop(f.samplers.heap);
        Drop(f.staging);
    }
    for (auto& obj : p.objects)
        if (obj.slotState == 1u)
            p.Release(obj);
    for (auto& block : p.blocks) {
        if (block.heap) {
            Drop(block.heap);
            block.mask = 0;
        }
    }
    for (u32 i = 0; i < kMaxComputePasses; ++i) {
        Drop(p.heldPipelines[i]);
        Drop(p.heldRoots[i]);
    }
    Drop(p.heldReadback);
    Drop(p.chain);
    Drop(p.drawIndexedSignature);
    Drop(p.dsv.heap);
    Drop(p.rtv.heap);
    Drop(p.queue);
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    Drop(p.timestampReadback);
    Drop(p.timestampHeap);
#endif
    Drop(p.fence);
    if (p.event)
        CloseHandle(p.event);
    if (p.dev) {
        p.Audit();
        p.AuditLiveObjects();
    }
    RetiredQueue::Release(p.reserve);
    Drop(p.info);
    Drop(p.dev);
    Drop(p.factory);
    p.~Impl();
    m_allocator.DeallocateRaw(m_impl, sizeof(Impl), alignof(Impl));
}
Result<void> D3D12Device::Impl::Status(HRESULT hr, const char* origin) {
    if (SUCCEEDED(hr))
        return Ok();
    if (dev && (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET ||
                FAILED(dev->GetDeviceRemovedReason()))) {
        if (SUCCEEDED(lastFatalHr))
            lastFatalHr = hr;
        owner.MarkDeviceLost(ErrorCode::DeviceLost);
    }
    return Fail(origin,
                owner.IsLost()        ? ErrorCode::DeviceLost
                : hr == E_OUTOFMEMORY ? ErrorCode::OutOfMemory
                                      : ErrorCode::InternalError,
                static_cast<u32>(hr));
}
namespace {
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
void CopyDredNodeName(D3D12Diagnostics& log, const char* nameA, const wchar_t* nameW) noexcept {
    if (nameA && nameA[0]) {
        snprintf(log.dredLastCommandList, sizeof(log.dredLastCommandList), "%s", nameA);
    } else if (nameW && nameW[0]) {
        WideCharToMultiByte(CP_UTF8, 0, nameW, -1, log.dredLastCommandList,
                            static_cast<int>(sizeof(log.dredLastCommandList)), nullptr, nullptr);
    }
}
void ParseDredBreadcrumbs1(D3D12Diagnostics& log, const D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1& bc1) noexcept {
    for (const auto* node = bc1.pHeadAutoBreadcrumbNode; node; node = node->pNext) {
        ++log.dredNodeCount;
        ++log.dredBreadcrumbs;
        log.dredTotalOps += node->BreadcrumbCount;
        if (node->pLastBreadcrumbValue) {
            const u32 done = *node->pLastBreadcrumbValue;
            log.dredCompletedOps += done;
            if (node->pCommandHistory && node->BreadcrumbCount > 0u) {
                const u32 idx = done < node->BreadcrumbCount ? done : (node->BreadcrumbCount - 1u);
                log.dredLastOp = static_cast<u32>(node->pCommandHistory[idx]);
            }
        }
        CopyDredNodeName(log, node->pCommandListDebugNameA, node->pCommandListDebugNameW);
    }
}
void ParseDredPageFault1(D3D12Diagnostics& log, const D3D12_DRED_PAGE_FAULT_OUTPUT1& pf1) noexcept {
    log.faultAddress = pf1.PageFaultVA;
    for (const auto* e = pf1.pHeadExistingAllocationNode; e; e = e->pNext)
        ++log.dredExistingAllocNodes;
    for (const auto* f = pf1.pHeadRecentFreedAllocationNode; f; f = f->pNext)
        ++log.dredFreedAllocNodes;
}
#endif
} // namespace

void D3D12Device::Impl::ReadDredDiagnostics() noexcept {
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    if (!dev || !log.validation)
        return;
    log.dredNodeCount = 0;
    log.dredBreadcrumbs = 0;
    log.dredTotalOps = 0;
    log.dredCompletedOps = 0;
    log.dredLastOp = 0;
    log.dredExistingAllocNodes = 0;
    log.dredFreedAllocNodes = 0;
    log.dredAutoBreadcrumbsHr = E_FAIL;
    log.dredPageFaultHr = E_FAIL;
    log.faultAddress = 0;
    log.dredCaptured = false;
    log.dredLastCommandList[0] = '\0';

    ID3D12DeviceRemovedExtendedData1* dred1 = nullptr;
    if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dred1)))) {
        D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1 bc1{};
        const HRESULT hrBc = dred1->GetAutoBreadcrumbsOutput1(&bc1);
        log.dredAutoBreadcrumbsHr = hrBc;
        if (SUCCEEDED(hrBc)) {
            log.dredCaptured = true;
            ParseDredBreadcrumbs1(log, bc1);
        }
        D3D12_DRED_PAGE_FAULT_OUTPUT1 pf1{};
        const HRESULT hrPf = dred1->GetPageFaultAllocationOutput1(&pf1);
        log.dredPageFaultHr = hrPf;
        if (SUCCEEDED(hrPf)) {
            log.dredCaptured = true;
            ParseDredPageFault1(log, pf1);
        }
        Drop(dred1);
        return;
    }

    ID3D12DeviceRemovedExtendedData* dred = nullptr;
    if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dred)))) {
        D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT data{};
        const HRESULT hrBc = dred->GetAutoBreadcrumbsOutput(&data);
        log.dredAutoBreadcrumbsHr = hrBc;
        if (SUCCEEDED(hrBc)) {
            log.dredCaptured = true;
            for (const auto* node = data.pHeadAutoBreadcrumbNode; node; node = node->pNext) {
                ++log.dredNodeCount;
                ++log.dredBreadcrumbs;
                log.dredTotalOps += node->BreadcrumbCount;
                if (node->pLastBreadcrumbValue) {
                    const u32 done = *node->pLastBreadcrumbValue;
                    log.dredCompletedOps += done;
                    if (node->pCommandHistory && node->BreadcrumbCount > 0u) {
                        const u32 idx = done < node->BreadcrumbCount ? done : (node->BreadcrumbCount - 1u);
                        log.dredLastOp = static_cast<u32>(node->pCommandHistory[idx]);
                    }
                }
                CopyDredNodeName(log, node->pCommandListDebugNameA, node->pCommandListDebugNameW);
            }
        }
        D3D12_DRED_PAGE_FAULT_OUTPUT fault{};
        const HRESULT hrPf = dred->GetPageFaultAllocationOutput(&fault);
        log.dredPageFaultHr = hrPf;
        if (SUCCEEDED(hrPf)) {
            log.dredCaptured = true;
            log.faultAddress = fault.PageFaultVA;
            for (const auto* e = fault.pHeadExistingAllocationNode; e; e = e->pNext)
                ++log.dredExistingAllocNodes;
            for (const auto* f = fault.pHeadRecentFreedAllocationNode; f; f = f->pNext)
                ++log.dredFreedAllocNodes;
        }
        Drop(dred);
    }
#endif
}
void D3D12Device::OnDeviceLostMarked(ErrorCode) noexcept {
    if (!m_impl || !m_impl->dev)
        return;
    auto& p = *m_impl;
    p.obsolete = true;
    p.acquired = {};
    p.presentValue = 0;
    FlushComputeCache();
    HRESULT reason = p.dev->GetDeviceRemovedReason();
    if (SUCCEEDED(reason) && FAILED(p.lastFatalHr))
        reason = p.lastFatalHr;
    p.log.removedReason = reason;
    p.ReadDredDiagnostics();
}
void D3D12Device::Impl::Audit() {
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    if (!info)
        return;
    if (info->GetNumMessagesDiscardedByMessageCountLimit() != 0u)
        ++log.errors;
    alignas(D3D12_MESSAGE) u8 stackMem[8192]{};
    const u64 count = info->GetNumStoredMessages();
    for (u64 i = 0; i < count; ++i) {
        SIZE_T bytes = 0;
        if (FAILED(info->GetMessage(i, nullptr, &bytes)) || bytes == 0u) {
            ++log.errors;
            continue;
        }
        u8* dynamicMem = nullptr;
        D3D12_MESSAGE* msg = nullptr;
        if (bytes <= sizeof(stackMem)) {
            msg = reinterpret_cast<D3D12_MESSAGE*>(stackMem);
        } else {
            dynamicMem = static_cast<u8*>(owner.m_allocator.AllocateRaw(bytes, alignof(D3D12_MESSAGE)));
            if (!dynamicMem) {
                ++log.errors;
                continue;
            }
            msg = reinterpret_cast<D3D12_MESSAGE*>(dynamicMem);
        }
        if (FAILED(info->GetMessage(i, msg, &bytes))) {
            ++log.errors;
            if (dynamicMem)
                owner.m_allocator.DeallocateRaw(dynamicMem, bytes, alignof(D3D12_MESSAGE));
            continue;
        }
        if (msg->Severity <= D3D12_MESSAGE_SEVERITY_ERROR)
            ++log.errors;
        else if (msg->Severity == D3D12_MESSAGE_SEVERITY_WARNING)
            ++log.warnings;
        if (msg->Severity <= D3D12_MESSAGE_SEVERITY_WARNING) {
            OutputDebugStringA(msg->pDescription);
            fprintf(stderr, "D3D12_DEBUG[sev=%d id=%d]: %s\n", static_cast<int>(msg->Severity),
                    static_cast<int>(msg->ID), msg->pDescription);
        }
        if (dynamicMem)
            owner.m_allocator.DeallocateRaw(dynamicMem, bytes, alignof(D3D12_MESSAGE));
    }
    info->ClearStoredMessages();
#endif
}
void D3D12Device::Impl::AuditLiveObjects() noexcept {
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    if (!log.validation || !dev || !info)
        return;
    ID3D12DebugDevice* debugDev = nullptr;
    if (FAILED(dev->QueryInterface(IID_PPV_ARGS(&debugDev)))) {
        ++log.errors;
        return;
    }
    // Drain any messages emitted while obtaining the debug interface as well.
    Audit();
    const HRESULT reported = debugDev->ReportLiveDeviceObjects(D3D12_RLDO_DETAIL | D3D12_RLDO_IGNORE_INTERNAL);
    Drop(debugDev);
    if (FAILED(reported) || info->GetNumMessagesDiscardedByMessageCountLimit() != 0u) {
        ++log.errors;
        return;
    }
    bool complete = true;
    bool sawDevice = false;
    alignas(D3D12_MESSAGE) u8 stackMem[8192]{};
    const u64 count = info->GetNumStoredMessages();
    for (u64 i = 0; i < count; ++i) {
        SIZE_T bytes = 0;
        if (FAILED(info->GetMessage(i, nullptr, &bytes)) || bytes == 0u) {
            complete = false;
            continue;
        }
        u8* dynamicMem = nullptr;
        D3D12_MESSAGE* msg = nullptr;
        if (bytes <= sizeof(stackMem)) {
            msg = reinterpret_cast<D3D12_MESSAGE*>(stackMem);
        } else {
            dynamicMem = static_cast<u8*>(owner.m_allocator.AllocateRaw(bytes, alignof(D3D12_MESSAGE)));
            if (!dynamicMem) {
                complete = false;
                continue;
            }
            msg = reinterpret_cast<D3D12_MESSAGE*>(dynamicMem);
        }
        if (SUCCEEDED(info->GetMessage(i, msg, &bytes))) {
            // The device itself still holds refs (dev + info) while ReportLiveDeviceObjects runs;
            // any other live D3D12 child object indicates a real COM resource leak.
            if (msg->ID == D3D12_MESSAGE_ID_LIVE_DEVICE) {
                sawDevice = true;
            } else if (msg->Severity <= D3D12_MESSAGE_SEVERITY_WARNING ||
                       msg->ID == D3D12_MESSAGE_ID_LIVE_SWAPCHAIN ||
                       (msg->ID >= D3D12_MESSAGE_ID_LIVE_COMMANDQUEUE &&
                        msg->ID <= D3D12_MESSAGE_ID_LIVE_COMMANDSIGNATURE) ||
                       msg->ID == D3D12_MESSAGE_ID_LIVE_PIPELINELIBRARY) {
                ++log.liveLeaks;
                ++log.errors;
                OutputDebugStringA(msg->pDescription);
                fprintf(stderr, "D3D12_LIVE_LEAK[id=%d]: %s\n", static_cast<int>(msg->ID),
                        msg->pDescription);
            }
        } else {
            complete = false;
        }
        if (dynamicMem)
            owner.m_allocator.DeallocateRaw(dynamicMem, bytes, alignof(D3D12_MESSAGE));
    }
    log.liveAuditComplete = complete && sawDevice;
    if (!log.liveAuditComplete)
        ++log.errors;
    info->ClearStoredMessages();
#endif
}
FormatCapabilities D3D12Device::GetFormatCapabilities(Format format) const noexcept {
    D3D12_FEATURE_DATA_FORMAT_SUPPORT data{NativeFormat(format)};
    if (!m_impl || !m_impl->dev || !data.Format ||
        FAILED(m_impl->dev->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &data, sizeof(data))))
        return {};
    auto caps = DeviceBase::GetFormatCapabilities(format);
    caps.msaaSampleMask &= 1u;
    caps.storage = false;
    caps.sampled &= (data.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE) != 0;
    caps.linearFilter &= caps.sampled;
    caps.renderAttachment &= (data.Support1 & (IsDepthFormat(format) ? D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL
                                                                     : D3D12_FORMAT_SUPPORT1_RENDER_TARGET)) != 0;
    caps.blendable &= (data.Support1 & D3D12_FORMAT_SUPPORT1_BLENDABLE) != 0;
    return caps;
}
Result<void> D3D12Device::Impl::Init(bool validation) {
    if (validation) {
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
        return Fail("validation requires a development build", ErrorCode::UnsupportedPlatform);
#else
        ID3D12Debug1* debug = nullptr;
        const HRESULT debugHr = D3D12GetDebugInterface(IID_PPV_ARGS(&debug));
        if (FAILED(debugHr)) {
            return Fail("D3D12 Debug Layer and GBV unavailable", ErrorCode::UnsupportedPlatform,
                        static_cast<u32>(debugHr));
        }
        debug->EnableDebugLayer();
        debug->SetEnableGPUBasedValidation(TRUE);
        Drop(debug);
        ID3D12DeviceRemovedExtendedDataSettings1* settings1 = nullptr;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&settings1)))) {
            settings1->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
            settings1->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
            settings1->SetBreadcrumbContextEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
            Drop(settings1);
        } else {
            ID3D12DeviceRemovedExtendedDataSettings* settings = nullptr;
            const HRESULT dredHr = D3D12GetDebugInterface(IID_PPV_ARGS(&settings));
            if (FAILED(dredHr)) {
                return Fail("DRED unavailable", ErrorCode::UnsupportedPlatform, static_cast<u32>(dredHr));
            }
            settings->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
            settings->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
            Drop(settings);
        }
#endif
    }
    HRESULT hr = CreateDXGIFactory2(validation ? DXGI_CREATE_FACTORY_DEBUG : 0, IID_PPV_ARGS(&factory));
    if (FAILED(hr))
        return Status(hr, "DXGI factory");
    for (u32 i = 0;; ++i) {
        IDXGIAdapter1* adapter = nullptr;
        hr = factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
        if (hr == DXGI_ERROR_NOT_FOUND)
            break;
        if (FAILED(hr))
            return Status(hr, "DXGI adapter enumeration");
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ||
            FAILED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&dev)))) {
            Drop(adapter);
            continue;
        }
        D3D12_FEATURE_DATA_D3D12_OPTIONS opts{};
        D3D12_FEATURE_DATA_SHADER_MODEL sm{D3D_SHADER_MODEL_6_0};
        if (SUCCEEDED(dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &opts, sizeof(opts)))) {
            log.bindingTier = static_cast<u32>(opts.ResourceBindingTier);
            log.vendorId = desc.VendorId;
            log.deviceId = desc.DeviceId;
            log.dedicatedVideoMemory = static_cast<u64>(desc.DedicatedVideoMemory);
            WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, log.adapter, sizeof(log.adapter), nullptr, nullptr);
            if (log.bindingTier >= 2 &&
                SUCCEEDED(dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm))) &&
                sm.HighestShaderModel >= D3D_SHADER_MODEL_6_0 &&
                owner.GetFormatCapabilities(Format::RGBA8Unorm).renderAttachment &&
                owner.GetFormatCapabilities(Format::BGRA8Unorm).renderAttachment &&
                owner.GetFormatCapabilities(Format::D32Float).renderAttachment &&
                owner.GetFormatCapabilities(Format::D24UnormS8Uint).renderAttachment) {
                // The selected adapter's UMD package version is stable across
                // boots. Never fabricate a version from an adapter name or LUID.
                LARGE_INTEGER version{};
                if (desc.VendorId && desc.DeviceId &&
                    adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &version) == S_OK && version.QuadPart) {
                    const u64 bits = static_cast<u64>(version.QuadPart);
                    const int length = snprintf(cacheDriverVersion, sizeof(cacheDriverVersion), "%u.%u.%u.%u",
                                                static_cast<u32>(bits >> 48u), static_cast<u32>(bits >> 32u) & 0xffffu,
                                                static_cast<u32>(bits >> 16u) & 0xffffu, static_cast<u32>(bits) & 0xffffu);
                    if (length > 0 && static_cast<size_t>(length) < sizeof(cacheDriverVersion)) {
                        cacheVendorId = desc.VendorId;
                        cacheDeviceId = desc.DeviceId;
                    }
                }
                Drop(adapter);
                break;
            }
        }
        Drop(adapter);
        Drop(dev);
    }
    if (!dev)
        return Fail("hardware FL12_0 SM6 Tier2 RGBA8/BGRA8 D32 D24S8 required", ErrorCode::UnsupportedPlatform);
    if (validation) {
        hr = dev->QueryInterface(IID_PPV_ARGS(&info));
        if (FAILED(hr))
            return Fail("InfoQueue unavailable", ErrorCode::InvalidState, static_cast<u32>(hr));
    }
    log.validation = validation;
    log.suppressedMessages = 0;
    log.dpi = surface.Dpi();
    D3D12_COMMAND_QUEUE_DESC q{};
    hr = dev->CreateCommandQueue(&q, IID_PPV_ARGS(&queue));
    if (SUCCEEDED(hr))
        hr = dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    if (SUCCEEDED(hr))
        hr = rtv.Init(dev, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kSlots, false);
    if (SUCCEEDED(hr))
        hr = dsv.Init(dev, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, kSlots, false);
    if (FAILED(hr))
        return Status(hr, "D3D12 queue/fence/attachment heap");
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    (void)queue->SetName(L"NovaD3D12DirectQueue");
    (void)fence->SetName(L"NovaD3D12FrameFence");
#endif
    event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event)
        return Fail("fence event");
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5{};
    // Tier 0 implements render passes in the D3D12 runtime. This clear
    // needs no driver acceleration, UAV writes or simultaneous access.
    const bool canClearWithPass =
            SUCCEEDED(dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5, sizeof(options5))) &&
            (options5.RenderPassesTier == D3D12_RENDER_PASS_TIER_0 ||
             options5.RenderPassesTier == D3D12_RENDER_PASS_TIER_1 ||
             options5.RenderPassesTier == D3D12_RENDER_PASS_TIER_2);
    for (u32 fi = 0; fi < kFrames; ++fi) {
        auto& f = frames[fi];
        hr = dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&f.allocator));
        if (SUCCEEDED(hr))
            hr = dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, f.allocator, nullptr, IID_PPV_ARGS(&f.list));
        if (SUCCEEDED(hr) && canClearWithPass)
            (void)f.list->QueryInterface(IID_PPV_ARGS(&f.passList));
        if (SUCCEEDED(hr))
            hr = f.list->Close();
        if (SUCCEEDED(hr))
            hr = f.views.Init(dev, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kResources, true);
        if (SUCCEEDED(hr))
            hr = f.samplers.Init(dev, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, kSamplers, true);
        if (FAILED(hr))
            return Status(hr, "D3D12 frame creation");
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
        wchar_t label[48]{};
        swprintf(label, 48, L"NovaD3D12CmdList_%u", fi);
        (void)f.list->SetName(label);
        swprintf(label, 48, L"NovaD3D12CmdAlloc_%u", fi);
        (void)f.allocator->SetName(label);
#endif
    }
    owner.m_caps.limits.maxUniformBufferBindingSize = 65536;
    owner.m_caps.limits.maxTextureDimension2D = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    owner.m_caps.limits.maxTextureArrayLayers = 1;
    owner.m_caps.limits.maxVertexTextureImageUnits = 128u;
    owner.m_caps.limits.maxFragmentTextureImageUnits = 128u;
    owner.m_caps.limits.maxCombinedTextureImageUnits = 128u;
    owner.m_caps.limits.hasPerStageTextureUnitLimits = true;
    owner.m_caps.limits.maxVertexBufferStride = 2048u;
    owner.m_caps.limits.maxVertexBufferOffset = 0xFFFFFFFFull;
    owner.m_caps.limits.readbackRowAlignment = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
    owner.m_caps.limits.readbackOffsetAlignment = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
    owner.m_caps.limits.supportsIntegerVertexAttributes = true;
    owner.m_caps.limits.supportsInstancedStepRate = true;
    owner.m_caps.limits.supportsVertexBufferOffset = true;
    owner.m_caps.limits.supportsAsyncReadback = true;
    D3D12_INDIRECT_ARGUMENT_DESC indArg{};
    indArg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
    D3D12_COMMAND_SIGNATURE_DESC sigDesc{};
    sigDesc.ByteStride = 20u;
    sigDesc.NumArgumentDescs = 1u;
    sigDesc.pArgumentDescs = &indArg;
    if (FAILED(dev->CreateCommandSignature(&sigDesc, nullptr, IID_PPV_ARGS(&drawIndexedSignature)))) {
        Drop(drawIndexedSignature);
    }
    owner.m_caps.features = owner.m_caps.features | Feature::Compute | Feature::StorageBuffer;
    owner.m_caps.limits.maxStorageBufferBindingSize = 128u * 1024u * 1024u;
    owner.m_caps.limits.minStorageBufferOffsetAlignment = 256u;
    owner.m_caps.limits.maxComputeWorkgroupSizeX = D3D12_CS_THREAD_GROUP_MAX_X;
    owner.m_caps.limits.maxComputeWorkgroupSizeY = D3D12_CS_THREAD_GROUP_MAX_Y;
    owner.m_caps.limits.maxComputeWorkgroupSizeZ = D3D12_CS_THREAD_GROUP_MAX_Z;
    owner.m_caps.limits.supportsDrawIndexedIndirect = (drawIndexedSignature != nullptr);
    owner.m_caps.limits.isLiveHardwareReport = true;
    log.computeReady = true;
    log.indirectReady = (drawIndexedSignature != nullptr);
    return Ok();
}

#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
#error This probe is restricted to the standalone D3D12 recovery test.
#endif
Result<void> D3D12Device::RemoveLocalTestDevice(bool injectShutdownWarning) {
    auto ready = EnsureOperational();
    if (ready.IsErr())
        return ready;
    auto& p = *m_impl;
    DWORD process = 0;
    const HWND window = static_cast<HWND>(p.surface.Window());
    if (GetWindowThreadProcessId(window, &process) != GetCurrentThreadId() || process != GetCurrentProcessId() ||
        IsWindowVisible(window) || !p.chain || !p.log.presents || p.acquired.valid)
        return Fail("expected a private idle test window");
    auto idle = WaitIdle();
    if (idle.IsErr())
        return idle;
    ID3D12Device5* local = nullptr;
    const HRESULT hr = p.dev->QueryInterface(IID_PPV_ARGS(&local));
    if (FAILED(hr))
        return Fail("ID3D12Device5 unavailable", ErrorCode::UnsupportedPlatform, static_cast<u32>(hr));
    if (injectShutdownWarning &&
        (!p.info || FAILED(p.info->AddApplicationMessage(D3D12_MESSAGE_SEVERITY_WARNING,
                                                        "N02 retired generation warning")))) {
        Drop(local);
        return Fail("expected validation info queue for shutdown negative control");
    }
    // Let the ordinary Poll path observe fence completion. Never mark loss on the test's behalf.
    local->RemoveDevice();
    Drop(local);
    return Ok();
}
Result<void> D3D12Device::InjectLocalTestDeviceReset() {
    auto ready = EnsureOperational();
    if (ready.IsErr())
        return ready;
    auto& p = *m_impl;
    DWORD process = 0;
    const HWND window = static_cast<HWND>(p.surface.Window());
    if (GetWindowThreadProcessId(window, &process) != GetCurrentThreadId() || process != GetCurrentProcessId() ||
        IsWindowVisible(window) || !p.chain || !p.log.presents)
        return Fail("expected a private test window with prior presents");
    p.injectPresentHr = DXGI_ERROR_DEVICE_RESET;
    return Ok();
}
bool D3D12Device::SelfTestDredParser(D3D12Diagnostics& out) noexcept {
    out = {};
    const D3D12_AUTO_BREADCRUMB_OP ops0[2]{D3D12_AUTO_BREADCRUMB_OP_RESOURCEBARRIER,
                                           D3D12_AUTO_BREADCRUMB_OP_CLEARRENDERTARGETVIEW};
    const D3D12_AUTO_BREADCRUMB_OP ops1[3]{D3D12_AUTO_BREADCRUMB_OP_RESOURCEBARRIER,
                                           D3D12_AUTO_BREADCRUMB_OP_DRAWINDEXEDINSTANCED,
                                           D3D12_AUTO_BREADCRUMB_OP_COPYBUFFERREGION};
    const UINT32 done0 = 2u;
    const UINT32 done1 = 1u;
    D3D12_AUTO_BREADCRUMB_NODE1 node1{};
    node1.pCommandListDebugNameW = L"NovaD3D12CmdList_1";
    node1.BreadcrumbCount = 3u;
    node1.pLastBreadcrumbValue = &done1;
    node1.pCommandHistory = ops1;
    node1.pNext = nullptr;

    D3D12_AUTO_BREADCRUMB_NODE1 node0{};
    node0.pCommandListDebugNameW = L"NovaD3D12CmdList_0";
    node0.BreadcrumbCount = 2u;
    node0.pLastBreadcrumbValue = &done0;
    node0.pCommandHistory = ops0;
    node0.pNext = &node1;

    D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1 bc1{};
    bc1.pHeadAutoBreadcrumbNode = &node0;
    ParseDredBreadcrumbs1(out, bc1);

    D3D12_DRED_ALLOCATION_NODE1 ex1{};
    ex1.ObjectNameW = L"RT_Color";
    D3D12_DRED_ALLOCATION_NODE1 ex0{};
    ex0.ObjectNameW = L"VB_Quad";
    ex0.pNext = &ex1;
    D3D12_DRED_ALLOCATION_NODE1 fr0{};
    fr0.ObjectNameW = L"Staging_Old";
    D3D12_DRED_PAGE_FAULT_OUTPUT1 pf1{};
    pf1.PageFaultVA = 0x0000000100042000ull;
    pf1.pHeadExistingAllocationNode = &ex0;
    pf1.pHeadRecentFreedAllocationNode = &fr0;
    ParseDredPageFault1(out, pf1);

    return out.dredNodeCount == 2u && out.dredBreadcrumbs == 2u && out.dredTotalOps == 5u &&
           out.dredCompletedOps == 3u &&
           out.dredLastOp == static_cast<u32>(D3D12_AUTO_BREADCRUMB_OP_DRAWINDEXEDINSTANCED) &&
           strcmp(out.dredLastCommandList, "NovaD3D12CmdList_1") == 0 &&
           out.faultAddress == 0x0000000100042000ull && out.dredExistingAllocNodes == 2u &&
           out.dredFreedAllocNodes == 1u;
}
#endif

bool D3D12Device::ConfirmRemoval() noexcept {
    if (!m_initialized || !m_impl || !m_impl->dev) {
        return false;
    }
    auto& p = *m_impl;
    // A timeout or failed signal may already have set IsLost(). Only the
    // device itself can confirm removal, including after a previous timeout.
    const HRESULT reason = p.dev->GetDeviceRemovedReason();
    if (SUCCEEDED(reason)) {
        return false;
    }
    if (!IsLost()) {
        MarkDeviceLost(ErrorCode::DeviceLost);
    } else if (p.log.removedReason != reason && !p.log.dredCaptured) {
        p.ReadDredDiagnostics();
    }
    p.log.removedReason = reason;
    return true;
}

bool D3D12Device::PollShutdown(u64& marker) noexcept {
    if (m_shutdown == ShutdownFence::Drained || ConfirmRemoval()) {
        return true;
    }
    if (!m_initialized || !m_impl || !m_impl->dev || !m_impl->queue || !m_impl->fence) {
        return false;
    }
    auto& p = *m_impl;
    // Bypass WaitIdle and Poll. This queue marker never enters the ordinary
    // submission table and must not advance any abandoned token.
    if (m_shutdown == ShutdownFence::Idle) {
        if (marker || p.serial >= UINT64_MAX - 1) {
            return false;
        }
        p.closing = true;
        const u64 next = p.serial + 1;
        if (p.queue->Signal(p.fence, next) == S_OK) {
            p.serial = next;
            marker = next;
            m_shutdown = ShutdownFence::Pending;
        }
        return false;
    }
    if (marker == UINT64_MAX || marker != p.serial) {
        return false;
    }
    const u64 reached = p.fence->GetCompletedValue();
    if (reached == UINT64_MAX || reached < marker) {
        return false;
    }
    m_shutdown = ShutdownFence::Drained;
    return true;
}

void D3D12Device::Poll() noexcept {
    if (!m_initialized || IsLost())
        return;
    auto& p = *m_impl;
    const u64 completed = p.fence->GetCompletedValue();
    if (completed == UINT64_MAX) {
        MarkDeviceLost(ErrorCode::DeviceLost);
        return;
    }
    for (auto& s : p.signals) {
        if (s.serial <= completed && s.token > m_completedValue)
            SetCompletedSubmissionValue(s.token);
    }
    DeviceBase::Poll();
}
Result<void> D3D12Device::Impl::Wait(u64 value) {
    owner.Poll();
    if (owner.IsLost())
        return Fail("device removed", ErrorCode::DeviceLost);
    // A removal sentinel is never a completion, even between two polls.
    u64 reached = fence->GetCompletedValue();
    if (reached != UINT64_MAX && reached < value) {
        ++log.fenceWaits;
        HRESULT hr = fence->SetEventOnCompletion(value, event);
        if (FAILED(hr))
            return Status(hr, "SetEventOnCompletion");
        reached = WaitForSingleObject(event, 10000) == WAIT_OBJECT_0 ? fence->GetCompletedValue() : 0;
    }
    if (reached == UINT64_MAX || reached < value) {
        owner.MarkDeviceLost(ErrorCode::DeviceLost);
        return Fail(reached == UINT64_MAX ? "fence lost" : "fence timeout", ErrorCode::DeviceLost);
    }
    owner.Poll();
    if (owner.IsLost())
        return Fail("device removed", ErrorCode::DeviceLost);
    Audit();
    return Ok();
}
Result<void> D3D12Device::WaitIdle() {
    auto r = EnsureOperational();
    if (r.IsErr())
        return r;
    auto& p = *m_impl;
    if (p.closing || m_shutdown != ShutdownFence::Idle) {
        return Fail("queue is draining");
    }
    if (p.serial >= kLastWorkSerial) {
        return Fail("queue serial exhausted", ErrorCode::OutOfCapacity);
    }
    HRESULT hr = p.queue->Signal(p.fence, ++p.serial);
    if (FAILED(hr))
        return p.Status(hr, "idle signal");
    return p.Wait(p.serial);
}
void D3D12Device::Impl::Release(Native& n) {
    Drop(n.resource);
    Drop(n.pso);
    Drop(n.root);
    if (n.shadow)
        owner.m_allocator.DeallocateRaw(n.shadow, n.bytes, 16);
    if (n.block) {
        --log.allocations;
        n.block->mask &= ~n.mask;
        if (!n.block->mask) {
            Drop(n.block->heap);
            --log.memoryBlocks;
        }
    }
    n = {};
    n.slotState = 2u;
}
void D3D12Device::OnBackendDestroy(ResourceKind kind, u64 raw, u64) noexcept {
    if (!m_impl || (kind != ResourceKind::Texture && kind != ResourceKind::Buffer &&
                    kind != ResourceKind::PipelineLayout && kind != ResourceKind::RenderPipeline))
        return;
    // MarkDeviceLost drains CPU deletion records even on a logical timeout.
    // Leave the native slots owned by Impl until teardown has proved safety.
    if (!IsLost()) {
        if (auto* n = m_impl->Find(kind, raw)) {
            m_impl->Release(*n);
        }
    }
}
Result<void> D3D12Device::Impl::Allocate(Native& n, D3D12_RESOURCE_DESC desc, D3D12_HEAP_FLAGS flags,
                                         const TextureDesc* texture) {
    const auto size = dev->GetResourceAllocationInfo(0, 1, &desc);
    if (size.SizeInBytes == UINT64_MAX || size.Alignment != kGranule)
        return Fail("unsupported allocation");
    const u64 pages = Align(size.SizeInBytes, kGranule) / kGranule;
    const u64 bits = pages >= 64 ? UINT64_MAX : (UINT64_C(1) << pages) - 1;
    HeapBlock* empty = nullptr;
    u32 offset = 0;
    for (auto& block : blocks) {
        if (!block.heap) {
            if (!empty)
                empty = &block;
            continue;
        }
        if (block.flags != flags)
            continue;
        for (u32 i = 0; i + pages <= 64; ++i) {
            if (!(block.mask & (bits << i))) {
                n.block = &block;
                offset = i;
                break;
            }
        }
        if (n.block)
            break;
    }
    if (!n.block) {
        if (!empty)
            return Fail("heap block limit", ErrorCode::OutOfCapacity);
        D3D12_HEAP_DESC h{};
        h.SizeInBytes = (pages > 64 ? pages : 64) * kGranule;
        h.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
        h.Flags = flags;
        auto hr = dev->CreateHeap(&h, IID_PPV_ARGS(&empty->heap));
        if (FAILED(hr))
            return Status(hr, "CreateHeap");
        empty->flags = flags;
        ++log.memoryBlocks;
        n.block = empty;
    }
    n.mask = bits << offset;
    n.block->mask |= n.mask;
    ++log.allocations;
    D3D12_CLEAR_VALUE clearVal{};
    const D3D12_CLEAR_VALUE* pClear = nullptr;
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER) {
        if ((desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) && texture && texture->hasOptimizedClearColor) {
            clearVal.Format = desc.Format;
            const auto& color = texture->optimizedClearColor;
            clearVal.Color[0] = color.r;
            clearVal.Color[1] = color.g;
            clearVal.Color[2] = color.b;
            clearVal.Color[3] = color.a;
            pClear = &clearVal;
        } else if (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) {
            clearVal.Format = desc.Format;
            clearVal.DepthStencil.Depth = 1.0f;
            clearVal.DepthStencil.Stencil = 0;
            pClear = &clearVal;
        }
    }
    auto hr = dev->CreatePlacedResource(n.block->heap, offset * kGranule, &desc, D3D12_RESOURCE_STATE_COMMON, pClear,
                                        IID_PPV_ARGS(&n.resource));
    return Status(hr, "CreatePlacedResource");
}
Result<BufferHandle> D3D12Device::CreateBuffer(const BufferDesc& d) {
    auto ready = EnsureOperational();
    if (ready.IsErr())
        return Result<BufferHandle>::Failure(ready.GetError());
    if (d.size == 0u || d.size > (UINT64_MAX - 255ull))
        return Fail<BufferHandle>("invalid buffer size", ErrorCode::InvalidArgument);
    auto h = DeviceBase::CreateBuffer(d);
    if (h.IsErr())
        return h;
    auto* n = m_impl->Find(ResourceKind::Buffer, h.Value().value, true);
    if (n) {
        n->logicalBytes = d.size;
        n->bytes = Align(d.size, 256);
        n->shadow = static_cast<u8*>(m_allocator.AllocateRaw(n->bytes, 16));
        if (n->shadow) {
            memset(n->shadow, 0, n->bytes);
            D3D12_RESOURCE_DESC bufDesc = BufferResource(n->bytes);
            if (HasUsage(d.usage, BufferUsage::Storage))
                bufDesc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            auto r = m_impl->Allocate(*n, bufDesc, D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS);
            if (r.IsOk())
                return h;
            DiscardUnpublished(h.Value());
            return Result<BufferHandle>::Failure(r.GetError());
        }
    }
    DiscardUnpublished(h.Value());
    return Fail<BufferHandle>("buffer storage unavailable", ErrorCode::OutOfMemory);
}
Result<void> D3D12Device::WriteBuffer(BufferHandle h, u64 offset, Span<const u8> bytes) {
    auto ready = EnsureOperational();
    if (ready.IsErr())
        return ready;
    auto d = GetBufferDesc(h);
    if (d.IsErr())
        return Result<void>::Failure(d.GetError());
    if (!bytes.Data() || bytes.Size() == 0u)
        return Fail("empty buffer write", ErrorCode::InvalidArgument);
    if (offset > d.Value().size || bytes.Size() > d.Value().size - offset)
        return Fail("buffer write out of bounds", ErrorCode::OutOfCapacity);
    auto* n = m_impl->Find(ResourceKind::Buffer, h.value);
    if (!n || (n->gpuWritten && (offset || bytes.Size() != d.Value().size)))
        return Fail("buffer requires complete refresh");
    auto r = ValidateAndTrackDirectBufferWrite(h, offset, bytes.Size());
    if (r.IsErr())
        return r;
    memcpy(n->shadow + offset, bytes.Data(), bytes.Size());
    n->gpuWritten = false;
    n->modified = n->modified > offset + bytes.Size() ? n->modified : offset + bytes.Size();
    return Ok();
}
Result<TextureHandle> D3D12Device::CreateTexture(const TextureDesc& d) {
    auto ready = EnsureOperational();
    if (ready.IsErr())
        return Result<TextureHandle>::Failure(ready.GetError());
    const auto caps = GetFormatCapabilities(d.format);
    if ((d.mipLevels == 0 && (d.extent.width > 1 || d.extent.height > 1)) ||
        (HasUsage(d.usage, TextureUsage::Sampled) && !caps.sampled) ||
        ((HasUsage(d.usage, TextureUsage::ColorAttachment) ||
          HasUsage(d.usage, TextureUsage::DepthStencilAttachment)) &&
         !caps.renderAttachment) ||
        d.dimension != TextureDimension::Dim2D || d.extent.depth != 1 || d.arrayLayers != 1 || d.sampleCount != 1 ||
        d.mipLevels > 1 || NativeFormat(d.format) == DXGI_FORMAT_UNKNOWN ||
        (HasUsage(d.usage, TextureUsage::Present) && (!m_impl || !m_impl->changing)))
        return Fail<TextureHandle>("unsupported texture", ErrorCode::UnsupportedPlatform);
    auto h = DeviceBase::CreateTexture(d);
    if (h.IsErr())
        return h;
    auto* n = m_impl->Find(ResourceKind::Texture, h.Value().value, true);
    if (!n) {
        DiscardUnpublished(h.Value());
        return Fail<TextureHandle>("texture budget", ErrorCode::OutOfCapacity);
    }
    auto& p = *m_impl;
    auto r = Ok();
    if (HasUsage(d.usage, TextureUsage::Present)) {
        n->backbuffer = true;
        r = p.Status(p.chain->GetBuffer(p.importing++, IID_PPV_ARGS(&n->resource)), "GetBuffer");
    } else {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = d.extent.width;
        desc.Height = d.extent.height;
        desc.DepthOrArraySize = desc.MipLevels = 1;
        desc.Format = NativeFormat(d.format);
        desc.SampleDesc.Count = 1;
        if (HasUsage(d.usage, TextureUsage::ColorAttachment)) {
            desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
            if (!d.hasOptimizedClearColor)
                n->dynamicClearFormat = desc.Format;
        }
        if (HasUsage(d.usage, TextureUsage::DepthStencilAttachment))
            desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        r = p.Allocate(*n, desc,
                       desc.Flags ? D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES
                                  : D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES,
                       &d);
    }
    if (r.IsErr()) {
        DiscardUnpublished(h.Value());
        return Result<TextureHandle>::Failure(r.GetError());
    }
    const auto slot = static_cast<u32>(n - p.objects);
    if (HasUsage(d.usage, TextureUsage::ColorAttachment))
        p.dev->CreateRenderTargetView(n->resource, nullptr, p.rtv.Cpu(slot));
    if (IsDepthFormat(d.format))
        p.dev->CreateDepthStencilView(n->resource, nullptr, p.dsv.Cpu(slot));
    return h;
}
Result<TextureViewHandle> D3D12Device::CreateTextureView(TextureHandle h, const TextureViewDesc& d) {
    auto tex = GetTextureDesc(h);
    if (tex.IsErr())
        return Result<TextureViewHandle>::Failure(tex.GetError());
    if (HasUsage(tex.Value().usage, TextureUsage::Present) && !m_impl->changing)
        return Fail<TextureViewHandle>("borrowed swapchain image");
    return DeviceBase::CreateTextureView(h, d);
}
Result<void> D3D12Device::DestroyTextureView(TextureViewHandle h) {
    auto* n = m_impl ? m_impl->View(h) : nullptr;
    if (n && n->backbuffer && !m_impl->changing)
        return Fail("borrowed swapchain view");
    return DeviceBase::DestroyTextureView(h);
}
