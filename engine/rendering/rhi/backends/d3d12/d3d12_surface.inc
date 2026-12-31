Result<SwapchainHandle> D3D12Device::CreateSwapchain(const SwapchainDesc& d) {
    auto ready = EnsureOperational();
    if (ready.IsErr())
        return Result<SwapchainHandle>::Failure(ready.GetError());
    if (!m_impl || m_impl->chain || d.surface != &m_impl->surface || d.imageCount < 2 || d.imageCount > 8 ||
        (d.format != Format::RGBA8Unorm && d.format != Format::BGRA8Unorm))
        return Fail<SwapchainHandle>("expected active flip surface with 2..8 RGBA8/BGRA8 buffers");
    if (d.surface->State() != SurfaceState::Active)
        return Fail<SwapchainHandle>("surface minimized or inactive", ErrorCode::SurfaceLost);
    auto& p = *m_impl;
    const auto extent = d.surface->Extent();
    if (!extent.width || !extent.height || (d.width && d.width != extent.width) || (d.height && d.height != extent.height))
        return Fail<SwapchainHandle>("stale window extent", ErrorCode::SurfaceLost);
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = extent.width;
    desc.Height = extent.height;
    desc.BufferCount = d.imageCount;
    desc.Format = NativeFormat(d.format);
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_SHADER_INPUT;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    IDXGISwapChain1* chain = nullptr;
    HWND hwnd = static_cast<HWND>(p.surface.Window());
    HRESULT hr = p.factory->CreateSwapChainForHwnd(p.queue, hwnd, &desc, nullptr, nullptr, &chain);
    if (SUCCEEDED(hr))
        hr = p.factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    if (SUCCEEDED(hr))
        hr = chain->QueryInterface(IID_PPV_ARGS(&p.chain));
    Drop(chain);
    if (FAILED(hr))
        return Result<SwapchainHandle>::Failure(p.Status(hr, "DXGI flip swapchain").GetError());
    p.changing = true;
    p.importing = 0;
    auto h = DeviceBase::CreateSwapchain(d);
    p.changing = false;
    if (h.IsErr()) {
        Drop(p.chain);
        return h;
    }
    p.log.imageCount = desc.BufferCount;
    p.log.dpi = p.surface.Dpi();
    p.swap = h.Value();
    p.vsync = d.vsync;
    p.obsolete = false;
    return h;
}
Result<SwapchainImage> D3D12Device::AcquireNextImage(SwapchainHandle h) {
    auto check = EnsureOperational();
    if (check.IsErr())
        return Result<SwapchainImage>::Failure(check.GetError());
    auto& p = *m_impl;
    ErrorCode code{};
    auto* s = m_swapchains.Find(h, code);
    if (!s || h != p.swap || s->acquired)
        return Fail<SwapchainImage>("invalid acquire state");
    const auto e = p.surface.Extent();
    if (p.obsolete || p.surface.State() != SurfaceState::Active || !e.width || !e.height ||
        e.width != s->extent.width || e.height != s->extent.height)
        return Fail<SwapchainImage>("surface changed", ErrorCode::SurfaceLost);
    const u32 i = p.chain->GetCurrentBackBufferIndex();
    if (i >= s->views.Size())
        return Fail<SwapchainImage>("DXGI index out of range");
    s->acquired = true;
    s->acquiredIndex = i;
    p.acquired = {s->textures.Data()[i], s->views.Data()[i], i, m_epoch, true};
    p.presentValue = 0;
    return Result<SwapchainImage>::Success(p.acquired);
}
Result<void> D3D12Device::Present(SwapchainHandle h, const SwapchainImage& image, SubmissionToken token) {
    auto ready = EnsureOperational();
    if (ready.IsErr())
        return ready;
    if (!m_impl || !token.value || token.value != m_impl->presentValue)
        return Fail("missing output submission");
    auto& p = *m_impl;
    const auto e = p.surface.Extent();
    ErrorCode code{};
    auto* s = m_swapchains.Find(h, code);
    if (!s || p.surface.State() != SurfaceState::Active || !e.width || !e.height ||
        e.width != s->extent.width || e.height != s->extent.height) {
        p.obsolete = true;
        if (s)
            s->acquired = false;
        p.acquired = {};
        p.presentValue = 0;
        return Fail("surface changed", ErrorCode::SurfaceLost);
    }
    auto r = DeviceBase::Present(h, image, token);
    if (r.IsErr())
        return r;
    p.acquired = {};
    p.presentValue = 0;
    HRESULT hr = S_OK;
#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
    if (FAILED(p.injectPresentHr)) {
        hr = p.injectPresentHr;
        p.injectPresentHr = S_OK;
    } else
#endif
    {
        hr = p.chain->Present(p.vsync ? 1 : 0, 0);
    }
    if (hr == DXGI_STATUS_OCCLUDED) {
#if defined(NOVA_DIRECT_PREVIEW_OCCLUSION)
        return Fail("window occluded", ErrorCode::SurfaceLost, static_cast<u32>(hr));
#else
        return Fail("window occluded", ErrorCode::SurfaceLost);
#endif
    }
    if (FAILED(hr)) {
        p.obsolete = true;
        return p.Status(hr, "Present");
    }
    ++p.log.presents;
    return Ok();
}
Result<void> D3D12Device::DestroySwapchain(SwapchainHandle h) {
    auto r = WaitIdle();
    if (r.IsErr())
        return r;
    ErrorCode code{};
    auto* s = m_swapchains.Find(h, code);
    if (!s)
        return Fail("invalid swapchain", code);
    auto& p = *m_impl;
    p.changing = true;
    p.acquired = {};
    s->acquired = false;
    p.presentValue = 0;
    r = DeviceBase::DestroySwapchain(h);
    p.changing = false;
    if (r.IsOk()) {
        Drop(p.chain);
        p.swap = {};
        p.log.imageCount = 0;
    }
    return r;
}
Result<void> D3D12Device::ReconfigureSwapchain(SwapchainHandle h, u32 width, u32 height) {
    auto ready = EnsureOperational();
    if (ready.IsErr())
        return ready;
    if (!m_impl || !width || !height || m_impl->surface.State() != SurfaceState::Active)
        return Fail("inactive surface", ErrorCode::SurfaceLost);
    ErrorCode code{};
    auto* s = m_swapchains.Find(h, code);
    if (!s)
        return Fail("invalid swapchain", code);
    auto& p = *m_impl;
    const auto extent = p.surface.Extent();
    if (width != extent.width || height != extent.height)
        return Fail("stale resize", ErrorCode::SurfaceLost);
    auto r = WaitIdle();
    if (r.IsErr())
        return r;
    // Ensure no client bindings retain old back buffers before dropping any DXGI references.
    for (size_t i = 0; i < s->views.Size(); ++i)
        if (TextureViewReferencedByBindGroup(s->views.Data()[i].value))
            return Fail("swapchain view still bound");
    p.obsolete = true;
    p.acquired = {};
    p.presentValue = 0;
    s->acquired = false;
    for (size_t i = 0; i < s->textures.Size(); ++i) {
        auto* n = p.Find(ResourceKind::Texture, s->textures.Data()[i].value);
        if (n)
            Drop(n->resource);
    }
    auto hr = p.chain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr))
        return p.Status(hr, "ResizeBuffers");
    p.changing = true;
    p.importing = 0;
    r = DeviceBase::ReconfigureSwapchain(h, width, height);
    p.changing = false;
    p.obsolete = r.IsErr();
    if (r.IsOk()) {
        ++p.log.swapchainResizes;
        p.log.dpi = p.surface.Dpi();
    }
    return r;
}
