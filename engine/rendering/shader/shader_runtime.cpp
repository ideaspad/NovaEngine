#include "shader/shader_runtime.hpp"

#include "shader/sorted_index.hpp"

#include <utility>

namespace nova::shader {

namespace {

[[nodiscard]] Error MakeRuntimeError(ErrorCode code, const char* message, uint32_t pos = 0) noexcept {
    return Error{code, StringView("Shader.Runtime"), StringView(message), pos};
}

[[nodiscard]] bool MatchesModule(const WarmupEntry& entry, const ShaderVariantArtifact& art) noexcept {
    Digest32 layout{};
    // Legacy v1 module fixtures can use symbolic layouts. Full IDs bind the digest.
    const bool digestLayout = entry.variantKey.View().Size() == 64u || entry.layout.View().Size() == 64u;
    return entry.backend == art.targetBackend && entry.binaryHash == art.payloadSha256 &&
           (entry.stage == rhi::ShaderStage::None || entry.stage == art.stage) &&
           (entry.reflectionHash.IsZero() || entry.reflectionHash == art.reflectionSha256) &&
           (!digestLayout || (ParseDigestHex(entry.layout.View(), layout) && layout == art.layoutSha256)) &&
           (!entry.hasOutputOrientation || entry.outputOrientation == art.surfaceKind);
}

} // namespace

DiskCacheIdentity ShaderLibrary::CurrentDiskCacheIdentity() const noexcept {
    DiskCacheIdentity id{};
    id.gpuVendorId = m_gpuVendorId;
    id.deviceId = m_deviceId;
    id.driverVersion = m_driverVersion.View();
    id.backendType = m_targetBackend;
    id.engineCacheVersion = m_engineCacheVersion;
    id.buildId = m_buildId.View();
    return id;
}

Result<void> ShaderLibrary::Initialize(AllocatorContext allocator,
                                       rhi::IDevice& device,
                                       const ShaderLibraryConfig& config) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid allocator", 1));
    }
    if (!IsSupportedShaderBackend(config.targetBackend)) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "unsupported target backend", 2));
    }
    const rhi::BackendType deviceBackend = device.GetBackendType();
    if (deviceBackend != rhi::BackendType::Null && deviceBackend != config.targetBackend) {
        return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::IncompatibleContent, "RHI device backend mismatches ShaderLibrary targetBackend", 3));
    }
    if (config.missingPolicy == MissingVariantPolicy::FallbackToVerified && config.fallbackVariantKey.IsEmpty()) {
        return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::InvalidArgument, "FallbackToVerified requires a non-empty fallbackVariantKey", 4));
    }

    Shutdown();

    String driverVer(allocator);
    String buildId(allocator);
    String fallbackKey(allocator);
    if (!driverVer.TryAssign(config.diskCacheIdentity.driverVersion) ||
        !buildId.TryAssign(config.diskCacheIdentity.buildId) ||
        !fallbackKey.TryAssign(config.fallbackVariantKey)) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "config string allocation failed", 5));
    }

    m_allocator = allocator;
    m_device = &device;
    m_deviceEpoch = device.GetEpoch();
    m_targetBackend = config.targetBackend;
    m_missingPolicy = config.missingPolicy;
    m_verifyPayloadDigestOnLoad = config.verifyPayloadDigestOnLoad;
    m_gpuVendorId = config.diskCacheIdentity.gpuVendorId;
    m_deviceId = config.diskCacheIdentity.deviceId;
    m_engineCacheVersion = config.diskCacheIdentity.engineCacheVersion;
    m_driverVersion = std::move(driverVer);
    m_buildId = std::move(buildId);
    m_fallbackVariantKey = std::move(fallbackKey);
    m_bundles = Array<ShaderArtifactBundle>(allocator);
    m_slots = Array<ModuleSlot>(allocator);
    m_lastStaleHeader = {};
    m_stats = ShaderRuntimeStats{};
    m_initialized = true;
    return Result<void>::Success();
}

void ShaderLibrary::SyncDeviceEpoch() noexcept {
    if (m_device == nullptr) {
        return;
    }
    const uint32_t currentEpoch = m_device->GetEpoch();
    if (currentEpoch != m_deviceEpoch) {
        // Device rebuild invalidated prior handles; drop cached entries without
        // issuing Destroy calls against the obsolete device epoch.
        for (size_t i = 0; i < m_slots.Size(); ++i) {
            m_slots.Data()[i].handle = {};
        }
        m_lastStaleHeader = {};
        m_stats.liveModules = 0;
        m_deviceEpoch = currentEpoch;
    }
}

void ShaderLibrary::ReleaseSlot(ModuleSlot& slot) noexcept {
    if (!slot.handle) {
        return;
    }
    if (m_device && !m_device->IsLost() && m_device->GetEpoch() == m_deviceEpoch) {
        if (m_device->DestroyShaderModule(slot.handle).IsErr()) {
            return; // A dependent pipeline may still hold the module.
        }
        ++m_stats.modulesDestroyed;
    }
    slot.handle = {};
    --m_stats.liveModules;
}

void ShaderLibrary::ClearModuleCache() noexcept {
    for (size_t i = 0; i < m_slots.Size(); ++i) {
        ReleaseSlot(m_slots.Data()[i]);
    }
}

void ShaderLibrary::Shutdown() noexcept {
    if (!m_initialized) {
        return;
    }
    ClearModuleCache();
    m_slots.Reset();
    m_bundles.Reset();
    m_driverVersion.Release();
    m_buildId.Release();
    m_fallbackVariantKey.Release();
    m_device = nullptr;
    m_deviceEpoch = 0;
    m_allocator = AllocatorContext{};
    m_initialized = false;
}

Result<MountReport> ShaderLibrary::MountBundle(Span<const uint8_t> bundleBytes,
                                               const BundleLoadOptions& options) noexcept {
    return MountChecked(bundleBytes, options, nullptr);
}

Result<MountReport> ShaderLibrary::MountProjectBundle(Span<const uint8_t> bundleBytes,
                                                      const WarmupManifest& expected) noexcept {
    if (!expected.IsLoaded() || expected.Backend() != m_targetBackend) {
        return Result<MountReport>::Failure(MakeRuntimeError(ErrorCode::IncompatibleContent, "unexpected project manifest"));
    }
    return MountChecked(bundleBytes, BundleLoadOptions{}, &expected);
}

Result<MountReport> ShaderLibrary::MountChecked(Span<const uint8_t> bundleBytes,
                                                const BundleLoadOptions& options,
                                                const WarmupManifest* expected) noexcept {
    if (!m_initialized) {
        return Result<MountReport>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "ShaderLibrary not initialized", 0));
    }

    ShaderArtifactBundle staged;
    const Result<void> loadRes = staged.LoadFromBytes(m_allocator, bundleBytes, options);
    if (loadRes.IsErr()) {
        if (loadRes.Code() == ErrorCode::CompileFailed) {
            ++m_stats.rejectedUncompiled;
        } else if (loadRes.Code() == ErrorCode::DuplicateKey) {
            ++m_stats.rejectedDuplicates;
        } else {
            ++m_stats.rejectedCorrupted;
        }
        return Result<MountReport>::Failure(loadRes.GetError());
    }

    if (staged.BundleBackend() != rhi::BackendType::Auto && staged.BundleBackend() != m_targetBackend) {
        ++m_stats.rejectedCrossBackend;
        return Result<MountReport>::Failure(MakeRuntimeError(
                ErrorCode::IncompatibleContent, "shader bundle target backend does not match ShaderLibrary backend", 1));
    }

    // Reject duplicate mount of an identical bundle digest.
    for (size_t i = 0; i < m_bundles.Size(); ++i) {
        if (m_bundles.TryGet(i)->BundleSha256().Equals(staged.BundleSha256())) {
            ++m_stats.rejectedDuplicates;
            return Result<MountReport>::Failure(
                    MakeRuntimeError(ErrorCode::AlreadyExists, "identical shader bundle is already mounted", 2));
        }
    }

    size_t accepted = 0;
    size_t filteredOut = 0;
    for (size_t i = 0; i < staged.VariantCount(); ++i) {
        const ShaderVariantArtifact* entry = staged.Entry(i);
        if (entry->targetBackend != m_targetBackend) {
            ++filteredOut;
            continue;
        }
        if (expected) {
            const WarmupEntry* row = expected->Find(entry->variantKey);
            Digest32 id{};
            if (!row || !ParseDigestHex(entry->variantKey, id) || row->stage == rhi::ShaderStage::None ||
                row->reflectionHash.IsZero() || !row->hasOutputOrientation || !MatchesModule(*row, *entry) ||
                row->samplerSlots != entry->samplerSlotCount) {
                ++m_stats.rejectedCorrupted;
                return Result<MountReport>::Failure(MakeRuntimeError(
                        ErrorCode::IncompatibleContent, "project module does not match manifest", static_cast<uint32_t>(i + 1u)));
            }
        }
        // Check collision against previously mounted bundles for our target backend.
        const ShaderVariantArtifact* existing = FindMountedVariant(entry->variantKey);
        if (existing != nullptr) {
            ++m_stats.rejectedDuplicates;
            return Result<MountReport>::Failure(MakeRuntimeError(
                    ErrorCode::DuplicateKey, "variantKey already mounted for target backend",
                    static_cast<uint32_t>(i + 1u)));
        }
        ++accepted;
    }

    if (staged.VariantCount() > 0 && accepted == 0) {
        ++m_stats.rejectedCrossBackend;
        return Result<MountReport>::Failure(MakeRuntimeError(
                ErrorCode::IncompatibleContent, "bundle contains zero variants matching ShaderLibrary target backend", 3));
    }

    MountReport report{};
    report.totalInBundle = staged.VariantCount();
    report.acceptedForTarget = accepted;
    report.filteredOutOtherBackends = filteredOut;
    report.bundleSha256 = staged.BundleSha256();

    // Bundle moves transfer their arrays without relocating the immutable artifacts.
    Array<ModuleSlot> slots(m_allocator);
    if (accepted > SIZE_MAX - m_slots.Size() || !slots.Reserve(m_slots.Size() + accepted)) {
        return Result<MountReport>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "shader index allocation failed"));
    }
    for (size_t i = 0; i < m_slots.Size(); ++i) {
        (void)slots.TryPushBack(m_slots.Data()[i]);
    }
    for (size_t i = 0; i < staged.VariantCount(); ++i) {
        if (staged.Entry(i)->targetBackend == m_targetBackend) {
            (void)slots.TryPushBack(ModuleSlot{staged.Entry(i)});
        }
    }
    detail::SortIndex(slots, [](const ModuleSlot& a, const ModuleSlot& b) noexcept {
        return detail::CompareKey(a.artifact->variantKey, b.artifact->variantKey) < 0;
    });

    if (!m_bundles.Reserve(m_bundles.Size() + 1u) || !m_bundles.TryPushBack(std::move(staged))) {
        return Result<MountReport>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "failed to store mounted bundle", 4));
    }

    m_slots = std::move(slots);
    ++m_stats.bundlesMounted;
    m_stats.variantsIndexedForTarget += accepted;
    m_stats.variantsFilteredOut += filteredOut;
    return Result<MountReport>::Success(report);
}

size_t ShaderLibrary::FindSlot(StringView key) const noexcept {
    const size_t i = detail::LowerBound(m_slots, [&](const ModuleSlot& slot) noexcept {
        return detail::CompareKey(slot.artifact->variantKey, key) < 0;
    });
    return i < m_slots.Size() && m_slots.Data()[i].artifact->variantKey == key ? i : m_slots.Size();
}

const ShaderVariantArtifact* ShaderLibrary::FindMountedVariant(StringView variantKey,
                                                               rhi::ShaderStage expectedStage) const noexcept {
    const ModuleSlot* slot = m_slots.TryGet(FindSlot(variantKey));
    return slot && (expectedStage == rhi::ShaderStage::None || slot->artifact->stage == expectedStage)
            ? slot->artifact : nullptr;
}

Result<AcquiredShader> ShaderLibrary::AcquireVariant(StringView variantKey,
                                                     rhi::ShaderStage expectedStage) noexcept {
    return AcquireVariantInternal(variantKey, expectedStage, true);
}

Result<AcquiredShader> ShaderLibrary::AcquireVariantInternal(StringView variantKey,
                                                             rhi::ShaderStage expectedStage,
                                                             bool allowFallback) noexcept {
    if (!m_initialized || m_device == nullptr) {
        return Result<AcquiredShader>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "ShaderLibrary not initialized", 0));
    }
    if (variantKey.IsEmpty()) {
        return Result<AcquiredShader>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "empty variantKey", 1));
    }
    if (m_device->IsLost()) {
        return Result<AcquiredShader>::Failure(MakeRuntimeError(ErrorCode::DeviceLost, "RHI device is lost", 2));
    }

    SyncDeviceEpoch();

    ModuleSlot* slot = m_slots.TryGet(FindSlot(variantKey));
    const ShaderVariantArtifact* artifact = slot ? slot->artifact : nullptr;
    if (artifact && expectedStage != rhi::ShaderStage::None && expectedStage != artifact->stage) {
        artifact = nullptr;
    }
    if (artifact && slot->handle) {
        const Result<rhi::ShaderStage> live = m_device->GetShaderStage(slot->handle);
        if (live.IsOk() && live.Value() == artifact->stage) {
            ++m_stats.cacheHits;
            return Result<AcquiredShader>::Success(AcquiredShader{
                    slot->handle, artifact->variantHash64, artifact->stage, m_targetBackend, true, false});
        }
        slot->handle = {};
        --m_stats.liveModules;
    }
    if (artifact == nullptr) {
        ++m_stats.variantMisses;
        if (allowFallback && m_missingPolicy == MissingVariantPolicy::FallbackToVerified &&
            !m_fallbackVariantKey.View().IsEmpty() && variantKey != m_fallbackVariantKey.View()) {
            const Result<AcquiredShader> fb =
                    AcquireVariantInternal(m_fallbackVariantKey.View(), expectedStage, false);
            if (fb.IsOk()) {
                ++m_stats.fallbackHits;
                AcquiredShader out = fb.Value();
                out.usedFallback = true;
                return Result<AcquiredShader>::Success(out);
            }
        }
        return Result<AcquiredShader>::Failure(MakeRuntimeError(ErrorCode::NotFound, "shader variant not found for target backend", 3));
    }

    if (!artifact->compiled) {
        ++m_stats.rejectedUncompiled;
        return Result<AcquiredShader>::Failure(MakeRuntimeError(ErrorCode::CompileFailed, "shader variant is uncompiled", 4));
    }
    if (artifact->targetBackend != m_targetBackend) {
        ++m_stats.rejectedCrossBackend;
        return Result<AcquiredShader>::Failure(
                MakeRuntimeError(ErrorCode::IncompatibleContent, "shader variant backend mismatch", 5));
    }

    if (m_verifyPayloadDigestOnLoad) {
        const Digest32 computedSha = ComputeSha256(artifact->payload);
        if (!computedSha.Equals(artifact->payloadSha256)) {
            ++m_stats.rejectedCorrupted;
            return Result<AcquiredShader>::Failure(
                    MakeRuntimeError(ErrorCode::IncompatibleContent, "shader payload SHA-256 verification failed at load", 6));
        }
        const uint64_t expectedHash = ComputeCanonicalVariantHash64(
                artifact->shaderId, artifact->variantKey, artifact->entryPoint, artifact->stage,
                artifact->targetBackend, artifact->payloadFormat, artifact->surfaceKind,
                artifact->layoutSha256, artifact->payloadSha256);
        if (expectedHash != artifact->variantHash64) {
            ++m_stats.rejectedCorrupted;
            return Result<AcquiredShader>::Failure(
                    MakeRuntimeError(ErrorCode::IncompatibleContent, "shader variant canonical hash mismatch at load", 7));
        }
    }

    const Result<void> validPayload = ValidatePayloadForTarget(
            artifact->targetBackend, artifact->payloadFormat, artifact->stage, artifact->payload, artifact->entryPoint);
    if (validPayload.IsErr()) {
        ++m_stats.rejectedCorrupted;
        return Result<AcquiredShader>::Failure(validPayload.GetError());
    }

    // 3. Create RHI ShaderModule and insert into cache.
    rhi::ShaderModuleDesc desc{};
    desc.label = artifact->variantKey;
    desc.stage = artifact->stage;
    desc.entryPoint = artifact->entryPoint;
    desc.source = StringView(reinterpret_cast<const char*>(artifact->payload.Data()), artifact->payload.Size());

    const Result<rhi::ShaderModuleHandle> created = m_device->CreateShaderModule(desc);
    if (created.IsErr()) {
        return Result<AcquiredShader>::Failure(created.GetError());
    }

    slot->handle = created.Value();

    ++m_stats.modulesCreated;
    ++m_stats.liveModules;
    ++m_stats.cacheMisses;

    AcquiredShader out{};
    out.handle = created.Value();
    out.variantHash64 = artifact->variantHash64;
    out.stage = artifact->stage;
    out.backend = m_targetBackend;
    out.fromCache = false;
    out.usedFallback = false;
    return Result<AcquiredShader>::Success(out);
}

Result<WarmupReport> ShaderLibrary::WarmupFromManifest(const WarmupManifest& manifest,
                                                       WarmupTier maxTier,
                                                       WarmupReport* outReport) noexcept {
    WarmupReport report{};
    if (outReport != nullptr) {
        *outReport = report;
    }
    if (!m_initialized || m_device == nullptr) {
        return Result<WarmupReport>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "ShaderLibrary not initialized", 0));
    }
    if (!manifest.IsLoaded()) {
        return Result<WarmupReport>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "warmup manifest not loaded", 1));
    }
    if (m_device->IsLost()) {
        return Result<WarmupReport>::Failure(MakeRuntimeError(ErrorCode::DeviceLost, "RHI device is lost", 2));
    }

    if (manifest.Backend() != m_targetBackend) {
        ++m_stats.rejectedCrossBackend;
        return Result<WarmupReport>::Failure(MakeRuntimeError(
                ErrorCode::IncompatibleContent, "warmup manifest backend does not match ShaderLibrary targetBackend", 3));
    }

    SyncDeviceEpoch();

    if (maxTier > WarmupTier::Optional) {
        return Result<WarmupReport>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "unknown warmup tier"));
    }
    const DiskCacheHeader& header = manifest.Header();
    report.diskCacheCompatible = header.MatchesRuntime(CurrentDiskCacheIdentity());

    // Verify every selected row before changing live state, including already-cached hits.
    const auto fail = [&](ErrorCode code, size_t i) noexcept {
        ++report.failed;
        ++m_stats.warmupEntriesFailed;
        if (report.firstError == ErrorCode::Ok) {
            report.firstError = code;
            report.firstFailedIndex = static_cast<uint32_t>(i + 1u);
        }
    };
    for (size_t i = 0; i < manifest.EntryCount(); ++i) {
        const WarmupEntry& entry = *manifest.Entry(i);
        if (entry.tier > maxTier) {
            continue;
        }
        ++report.totalEntries;
        ++m_stats.warmupEntriesProcessed;
        const ShaderVariantArtifact* art = FindMountedVariant(entry.variantKey.View());
        if (!art) {
            if (m_missingPolicy == MissingVariantPolicy::StrictFail) {
                ++m_stats.variantMisses;
                fail(ErrorCode::NotFound, i);
            }
            continue;
        }
        if (!MatchesModule(entry, *art)) {
            ++m_stats.rejectedCorrupted;
            fail(ErrorCode::IncompatibleContent, i);
        }
    }
    if (!report.failed && !report.diskCacheCompatible) {
        // The same stale on-disk header must not evict modules rebuilt in this session.
        Sha256Hasher hash;
        const uint32_t fields[] = {header.gpuVendorId, header.deviceId, static_cast<uint32_t>(header.backendType),
                                   header.engineCacheVersion, static_cast<uint32_t>(header.driverVersion.View().Size())};
        hash.Update(fields, sizeof(fields));
        hash.Update(header.driverVersion.View());
        hash.Update(header.buildId.View());
        const Digest32 stale = hash.Finalize();
        if (stale != m_lastStaleHeader) {
            ClearModuleCache();
            if (CachedModuleCount()) {
                return Result<WarmupReport>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "release dependent pipelines first"));
            }
            m_lastStaleHeader = stale;
            report.diskCacheResetRequired = true;
            ++m_stats.diskCacheInvalidations;
        }
    } else if (!report.failed) {
        m_lastStaleHeader = {};
    }

    if (!report.failed) {
        for (size_t i = 0; i < manifest.EntryCount(); ++i) {
            const WarmupEntry& entry = *manifest.Entry(i);
            if (entry.tier > maxTier) {
                continue;
            }
            const Result<AcquiredShader> acquired = AcquireVariant(entry.variantKey.View(), entry.stage);
            if (acquired.IsErr()) {
                fail(acquired.Code(), i);
                break;
            }
            const AcquiredShader& module = acquired.Value();
            if (!module.fromCache) {
                const StringView key = module.usedFallback ? m_fallbackVariantKey.View() : entry.variantKey.View();
                m_slots.Data()[FindSlot(key)].pending = true;
            }
            report.cacheHits += module.fromCache ? 1u : 0u;
            report.fallbackUsed += module.usedFallback ? 1u : 0u;
        }
        for (size_t i = 0; i < m_slots.Size(); ++i) {
            ModuleSlot& slot = m_slots.Data()[i];
            if (slot.pending && report.failed) {
                ReleaseSlot(slot);
            }
            slot.pending = false;
        }
        if (!report.failed) {
            report.succeeded = report.totalEntries;
            m_stats.warmupEntriesSucceeded += report.succeeded;
        }
    }
    if (outReport) {
        *outReport = report;
    }
    if (report.failed) {
        return Result<WarmupReport>::Failure(MakeRuntimeError(
                report.firstError, "warmup batch rejected", report.firstFailedIndex));
    }
    return Result<WarmupReport>::Success(report);
}

} // namespace nova::shader
