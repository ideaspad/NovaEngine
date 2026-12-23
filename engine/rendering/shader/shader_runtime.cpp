#include "shader/shader_runtime.hpp"

#include "shader/sorted_index.hpp"

#include <string.h>
#include <utility>

namespace nova::shader {

namespace {

#if defined(__EMSCRIPTEN__) && defined(NOVA_SHIPPING) && NOVA_SHIPPING
[[nodiscard]] __attribute__((noinline)) Error MakeRuntimeErrorShipping(ErrorCode code, uint32_t pos = 0) noexcept {
    return Error{code, StringView{}, StringView{}, pos};
}
[[nodiscard]] inline Error MakeRuntimeError(ErrorCode code, const char*, uint32_t pos = 0) noexcept {
    return MakeRuntimeErrorShipping(code, pos);
}
#else
[[nodiscard]] Error MakeRuntimeError(ErrorCode code, const char* message, uint32_t pos = 0) noexcept {
    return Error{code, StringView("Shader.Runtime"), StringView(message), pos};
}
#endif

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
    // The same device object can acquire a new epoch and driver identity.
    // Only NullDevice supports an explicitly synthetic identity from the config.
    if (m_device && m_device->GetBackendType() != rhi::BackendType::Null) {
        return DeviceDiskCacheIdentity(*m_device, m_targetBackend, m_buildId.View(), m_engineCacheVersion);
    }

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
#if defined(__EMSCRIPTEN__) && defined(NOVA_SHIPPING) && NOVA_SHIPPING
    if (config.targetBackend != rhi::BackendType::WebGL2 ||
        (config.graphicsProfile != rhi::GraphicsProfile::Invalid &&
         config.graphicsProfile != rhi::GraphicsProfile::WebWebGL2)) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "expected WebGL2 profile", 2));
    }
#endif
    if (config.graphicsProfile != rhi::GraphicsProfile::Invalid &&
        rhi::GraphicsBackend(config.graphicsProfile) != config.targetBackend) {
        return Result<void>::Failure(MakeRuntimeError(
                ErrorCode::IncompatibleContent, "graphics profile mismatches ShaderLibrary backend", 2));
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
    const DiskCacheIdentity runtime = deviceBackend == rhi::BackendType::Null
        ? config.diskCacheIdentity
        : DeviceDiskCacheIdentity(device, config.targetBackend, config.diskCacheIdentity.buildId,
                                  config.diskCacheIdentity.engineCacheVersion);
    if (!driverVer.TryAssign(runtime.driverVersion) ||
        !buildId.TryAssign(config.diskCacheIdentity.buildId) ||
        !fallbackKey.TryAssign(config.fallbackVariantKey)) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "config string allocation failed", 5));
    }

    m_allocator = allocator;
    m_device = &device;
    m_deviceEpoch = device.GetEpoch();
    m_targetBackend = config.targetBackend;
    m_graphicsProfile = config.graphicsProfile;
    if (m_graphicsProfile == rhi::GraphicsProfile::Invalid && m_targetBackend == rhi::BackendType::WebGL2) {
        m_graphicsProfile = rhi::GraphicsProfile::WebWebGL2;
    }
    m_metalMinIosVersion = config.metalMinIosVersion;
    m_metalMslVersion = config.metalMslVersion;
    m_missingPolicy = config.missingPolicy;
    m_verifyPayloadDigestOnLoad = config.verifyPayloadDigestOnLoad;
    m_gpuVendorId = runtime.gpuVendorId;
    m_deviceId = runtime.deviceId;
    m_engineCacheVersion = config.diskCacheIdentity.engineCacheVersion;
    m_driverVersion = std::move(driverVer);
    m_buildId = std::move(buildId);
    m_fallbackVariantKey = std::move(fallbackKey);
    m_bundles = Array<ShaderArtifactBundle>(allocator);
    m_slots = Array<ModuleSlot>(allocator);
    const Result<void> leaseInit = m_leases.Initialize(allocator);
    if (leaseInit.IsErr()) {
        return leaseInit;
    }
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
        m_leases.InvalidateOlderEpochs(currentEpoch);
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
    m_leases.Reset();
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

    if (m_targetBackend == rhi::BackendType::Metal) {
        return Result<MountReport>::Failure(MakeRuntimeError(
                ErrorCode::IncompatibleContent, "Metal requires a verified v2 package and a device lease"));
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
#if !defined(__EMSCRIPTEN__) || !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    if (m_targetBackend == rhi::BackendType::Metal) {
        desc.metalBindings = artifact->metalBindings;
        desc.payloadDigest = Span<const uint8_t>(artifact->payloadSha256.bytes, sizeof(artifact->payloadSha256.bytes));
    }
#endif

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

Result<void> ShaderLibrary::ReleasePackageLease(PackageLeaseToken lease) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "ShaderLibrary not initialized", 0));
    }
    return m_leases.ReleaseLease(lease);
}

bool ShaderLibrary::IsLeaseLive(PackageLeaseToken lease) const noexcept {
    if (!m_initialized || m_device == nullptr) {
        return false;
    }
    return m_leases.IsLive(lease, m_device->GetEpoch());
}

Result<MountReport> ShaderLibrary::MountPackageV2(
        const ShaderPackageManifest& manifest,
        Span<const NamedBundleBytes> bundles,
        PackageLeaseToken* outLease,
        ShaderPackageDiagnostic* outDiag) noexcept {
    if (outDiag != nullptr) {
        outDiag->Reset();
    }
    if (outLease != nullptr) {
        *outLease = {};
    }
    if (!m_initialized || m_device == nullptr) {
        return Result<MountReport>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "ShaderLibrary not initialized", 0));
    }
    if (!manifest.IsLoaded()) {
        return Result<MountReport>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "v2 manifest not loaded", 1));
    }
    SyncDeviceEpoch();

    if (manifest.Profile().nvshBackend != m_targetBackend ||
        (m_graphicsProfile != rhi::GraphicsProfile::Invalid && manifest.Profile().graphicsProfile != m_graphicsProfile)) {
        ++m_stats.rejectedCrossBackend;
        if (outDiag != nullptr) {
            outDiag->code = ShaderPackageErrorCode::Target;
            outDiag->errorCode = ErrorCode::IncompatibleContent;
        }
        return Result<MountReport>::Failure(
                Error{ErrorCode::IncompatibleContent, StringView("shader_target"),
                      StringView("v2 manifest target/backend mismatches ShaderLibrary"), 2});
    }

    // Collect distinct bundlePaths referenced by manifest stages.
    Array<StringView> neededPaths(m_allocator);
    for (size_t i = 0; i < manifest.StageCount(); ++i) {
        const StringView bp = manifest.Stage(i)->bundlePath.View();
        bool seen = false;
        for (size_t j = 0; j < neededPaths.Size(); ++j) {
            if (neededPaths[j] == bp) {
                seen = true;
                break;
            }
        }
        if (!seen) {
            if (!neededPaths.Reserve(neededPaths.Size() + 1u) || !neededPaths.TryPushBack(bp)) {
                return Result<MountReport>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "bundle path list alloc failed", 3));
            }
        }
    }

    // Every path must resolve to exactly one input. Reject extras and duplicates,
    // including duplicate records that would otherwise be hidden by a first match.
    if (bundles.Size() != neededPaths.Size()) {
        if (outDiag != nullptr) {
            outDiag->code = ShaderPackageErrorCode::Artifact;
            outDiag->errorCode = ErrorCode::IncompatibleContent;
        }
        return Result<MountReport>::Failure(
                Error{ErrorCode::IncompatibleContent, StringView("shader_artifact"),
                      StringView("NVSH bundle count disagrees with manifest paths"), 0u});
    }
    // Stage and strictly validate every referenced bundle BEFORE mutating live state.
    Array<ShaderArtifactBundle> stagedBundles(m_allocator);
    if (!stagedBundles.Reserve(neededPaths.Size())) {
        return Result<MountReport>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "staged bundle alloc failed", 4));
    }

    BundleLoadOptions strictOpts{};
    strictOpts.rejectUncompiled = true;
    strictOpts.verifyChecksums = true;
    strictOpts.validatePayloads = true;
    strictOpts.allowLegacyAutoBackend = false;
    strictOpts.expectedBackend = m_targetBackend;
    strictOpts.metalMinIosVersion = m_metalMinIosVersion;
    strictOpts.metalMslVersion = m_metalMslVersion;

    size_t totalAccepted = 0;
    size_t newVariants = 0;
    Digest32 firstSha{};
    for (size_t pi = 0; pi < neededPaths.Size(); ++pi) {
        const StringView bp = neededPaths[pi];
        const NamedBundleBytes* found = nullptr;
        for (size_t bi = 0; bi < bundles.Size(); ++bi) {
            if (bundles[bi].bundlePath == bp) {
                found = &bundles[bi];
                break;
            }
        }
        if (found == nullptr) {
            ++m_stats.rejectedCorrupted;
            if (outDiag != nullptr) {
                outDiag->code = ShaderPackageErrorCode::Artifact;
                outDiag->errorCode = ErrorCode::NotFound;
            }
            return Result<MountReport>::Failure(
                    Error{ErrorCode::NotFound, StringView("shader_artifact"),
                          StringView("missing NVSH bundle referenced by v2 manifest"), static_cast<uint32_t>(pi + 1u)});
        }

        ShaderArtifactBundle bundle;
        const Result<void> loaded = bundle.LoadFromBytes(m_allocator, found->bytes, strictOpts);
        if (loaded.IsErr()) {
            if (loaded.Code() == ErrorCode::CompileFailed) ++m_stats.rejectedUncompiled;
            else if (loaded.Code() == ErrorCode::DuplicateKey) ++m_stats.rejectedDuplicates;
            else ++m_stats.rejectedCorrupted;
            if (outDiag != nullptr) {
                outDiag->code = ShaderPackageErrorCode::Stage;
                outDiag->errorCode = loaded.Code();
            }
            return Result<MountReport>::Failure(loaded.GetError());
        }

        const Result<size_t> verified = manifest.ValidateBundleForPath(bundle, bp, outDiag);
        if (verified.IsErr()) {
            ++m_stats.rejectedCorrupted;
            return Result<MountReport>::Failure(verified.GetError());
        }

        if (pi == 0u) {
            firstSha = bundle.BundleSha256();
        }
        totalAccepted += verified.Value();

        // A new lease after device loss or a metadata-only reload can reuse an
        // identical CPU bundle. Always validate the incoming bytes and manifest
        // first. Never infer equality from the digest or the variant keys alone.
        bool reused = false;
        for (size_t existingIdx = 0; existingIdx < m_bundles.Size(); ++existingIdx) {
            const ShaderArtifactBundle& existing = m_bundles[existingIdx];
            if (!existing.BundleSha256().Equals(bundle.BundleSha256())) {
                continue;
            }
            if (existing.RawByteSize() != bundle.RawByteSize() ||
                memcmp(existing.RawBytes().Data(), bundle.RawBytes().Data(), bundle.RawByteSize()) != 0) {
                ++m_stats.rejectedDuplicates;
                return Result<MountReport>::Failure(MakeRuntimeError(ErrorCode::IncompatibleContent, "bundle digest collision", 5));
            }
            reused = true;
            break;
        }
        if (reused) {
            continue;
        }
        for (size_t vi = 0; vi < bundle.VariantCount(); ++vi) {
            const ShaderVariantArtifact* art = bundle.Entry(vi);
            if (FindMountedVariant(art->variantKey) != nullptr) {
                ++m_stats.rejectedDuplicates;
                return Result<MountReport>::Failure(MakeRuntimeError(ErrorCode::DuplicateKey, "variantKey already mounted", static_cast<uint32_t>(vi + 1u)));
            }
            for (size_t prevB = 0; prevB < stagedBundles.Size(); ++prevB) {
                if (stagedBundles[prevB].FindVariant(art->variantKey, m_targetBackend) != nullptr) {
                    ++m_stats.rejectedDuplicates;
                    return Result<MountReport>::Failure(MakeRuntimeError(ErrorCode::DuplicateKey, "duplicate variantKey across staged bundles", static_cast<uint32_t>(vi + 1u)));
                }
            }
            ++newVariants;
        }
        (void)stagedBundles.TryPushBack(std::move(bundle));
    }

    // Reserve all live containers and lease BEFORE committing any state change.
    Array<ModuleSlot> nextSlots(m_allocator);
    if (newVariants > SIZE_MAX - m_slots.Size() ||
        !nextSlots.Reserve(m_slots.Size() + newVariants) ||
        !m_bundles.Reserve(m_bundles.Size() + stagedBundles.Size())) {
        return Result<MountReport>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "package v2 mount reserve failed", 6));
    }
    const Result<PackageLeaseToken> leaseRes = m_leases.AcquireLease(m_deviceEpoch, manifest.ManifestSha256());
    if (leaseRes.IsErr()) {
        return Result<MountReport>::Failure(leaseRes.GetError());
    }

    // Atomic commit (no fallible operations below).
    for (size_t i = 0; i < m_slots.Size(); ++i) {
        (void)nextSlots.TryPushBack(m_slots.Data()[i]);
    }
    for (size_t bi = 0; bi < stagedBundles.Size(); ++bi) {
        (void)m_bundles.TryPushBack(std::move(stagedBundles.Data()[bi]));
        const ShaderArtifactBundle& committed = *m_bundles.TryGet(m_bundles.Size() - 1u);
        for (size_t vi = 0; vi < committed.VariantCount(); ++vi) {
            (void)nextSlots.TryPushBack(ModuleSlot{committed.Entry(vi)});
        }
    }
    detail::SortIndex(nextSlots, [](const ModuleSlot& a, const ModuleSlot& b) noexcept {
        return detail::CompareKey(a.artifact->variantKey, b.artifact->variantKey) < 0;
    });
    m_slots = std::move(nextSlots);

    m_stats.bundlesMounted += stagedBundles.Size();
    m_stats.variantsIndexedForTarget += newVariants;

    MountReport report{};
    report.totalInBundle = totalAccepted;
    report.acceptedForTarget = totalAccepted;
    report.filteredOutOtherBackends = 0;
    report.bundleSha256 = firstSha;
    if (outLease != nullptr) {
        *outLease = leaseRes.Value();
    }
    return Result<MountReport>::Success(report);
}

Result<PackageWarmupReport> ShaderLibrary::WarmupPackageTier(
        const ShaderPackageManifest& manifest,
        PackageLeaseToken lease,
        WarmupTier maxTier,
        StringView activeSceneId,
        const rhi::Limits& deviceLimits,
        const PipelinePrewarmSink& sink,
        PackageWarmupReport* outReport,
        ShaderPackageDiagnostic* outDiag,
        ShaderNowUsFn nowUs,
        double manifestParseUs) noexcept {
    PackageWarmupReport report{};
    report.timings.manifestParseUs = manifestParseUs;
    if (outReport != nullptr) {
        *outReport = report;
    }
    if (outDiag != nullptr) {
        outDiag->Reset();
    }
    if (!m_initialized || m_device == nullptr) {
        return Result<PackageWarmupReport>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "ShaderLibrary not initialized", 0));
    }
    if (!manifest.IsLoaded()) {
        return Result<PackageWarmupReport>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "v2 manifest not loaded", 1));
    }
    if (sink.resolveLayout == nullptr || sink.getOrCreatePipeline == nullptr) {
        return Result<PackageWarmupReport>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "pipeline prewarm sink callbacks required", 2));
    }
    if (m_device->IsLost()) {
        return Result<PackageWarmupReport>::Failure(MakeRuntimeError(ErrorCode::DeviceLost, "RHI device is lost", 3));
    }
    if (manifest.Profile().nvshBackend != m_targetBackend) {
        ++m_stats.rejectedCrossBackend;
        return Result<PackageWarmupReport>::Failure(MakeRuntimeError(ErrorCode::IncompatibleContent, "manifest backend mismatch", 4));
    }

    SyncDeviceEpoch();

    if (!m_leases.IsLiveForPackage(lease, m_deviceEpoch, manifest.ManifestSha256())) {
        if (outDiag != nullptr) {
            outDiag->code = ShaderPackageErrorCode::Device;
            outDiag->errorCode = ErrorCode::InvalidState;
        }
        return Result<PackageWarmupReport>::Failure(
                Error{ErrorCode::InvalidState, StringView("shader_device"),
                      StringView("package lease expired or mismatched manifest or device epoch"), 5});
    }

    const double totalStartUs = nowUs != nullptr ? nowUs() : 0.0;
    report.diskCacheCompatible = manifest.Header().MatchesRuntime(CurrentDiskCacheIdentity(), manifest.BackendName());
    report.builtinPipelinesRequired = static_cast<uint32_t>(manifest.BuiltinPipelines().Size());

    // Group active uses by logical identity (source, materialId, passId, orientation, attachments)
    // so descending k fallback evaluates once per logical use without skipping secondary pipelines
    // that differ in color/depth formats or sample count.
    struct LogicalUseKey {
        PipelineUseSource source = PipelineUseSource::Builtin;
        StringView materialId{};
        StringView passId{};
        ShaderSurfaceKind orientation = ShaderSurfaceKind::Direct;
        WarmupTier tier = WarmupTier::Bootstrap;
        size_t representativePipelineIndex = 0u;
    };
    auto attachmentsEqual = [](const PipelineRecordV2& a, const PipelineRecordV2& b) noexcept -> bool {
        if (a.sampleCount != b.sampleCount ||
            a.depthStencil.format != b.depthStencil.format ||
            a.colorTargets.Size() != b.colorTargets.Size()) {
            return false;
        }
        for (size_t ci = 0; ci < a.colorTargets.Size(); ++ci) {
            if (a.colorTargets[ci].format != b.colorTargets[ci].format) {
                return false;
            }
        }
        return true;
    };
    Array<LogicalUseKey> logicalUses(m_allocator);
    for (size_t i = 0; i < manifest.UseCount(); ++i) {
        const PipelineUseV2* u = manifest.Use(i);
        if (u->tier > maxTier) {
            continue;
        }
        if (u->tier == WarmupTier::Scene && !activeSceneId.IsEmpty() && u->sceneId.View() != activeSceneId) {
            continue;
        }
        const PipelineRecordV2* pipe = manifest.Pipeline(u->pipelineIndex);
        const ProgramRecordV2* prog = manifest.Program(pipe->programIndex);
        const StageRecordV2* vs = manifest.Stage(prog->vsIndex);
        const ShaderSurfaceKind orient = vs->outputOrientation;

        bool exists = false;
        for (size_t j = 0; j < logicalUses.Size(); ++j) {
            const LogicalUseKey& k = logicalUses[j];
            const PipelineRecordV2* repPipe = manifest.Pipeline(k.representativePipelineIndex);
            if (k.source == u->source && k.materialId == u->materialId.View() &&
                k.passId == u->passId.View() && k.orientation == orient &&
                repPipe != nullptr && attachmentsEqual(*repPipe, *pipe)) {
                if (u->tier < k.tier) {
                    logicalUses.Data()[j].tier = u->tier;
                }
                exists = true;
                break;
            }
        }
        if (!exists) {
            if (!logicalUses.Reserve(logicalUses.Size() + 1u) ||
                !logicalUses.TryPushBack(LogicalUseKey{
                        u->source, u->materialId.View(), u->passId.View(), orient, u->tier, u->pipelineIndex})) {
                return Result<PackageWarmupReport>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "logical use list alloc failed", 6));
            }
        }
    }

    Array<uint32_t> seenProgramIndices(m_allocator);
    for (size_t ui = 0; ui < logicalUses.Size(); ++ui) {
        const LogicalUseKey& lu = logicalUses[ui];
        const bool isOptional = (lu.tier == WarmupTier::Optional);
        if (!isOptional && lu.source == PipelineUseSource::Project) {
            ++report.projectPipelinesRequired;
        }

        const PipelineRecordV2* repPipe = manifest.Pipeline(lu.representativePipelineIndex);
        Array<rhi::Format> attColorFormats(m_allocator);
        AttachmentSelectionFilter attFilter{};
        const AttachmentSelectionFilter* attFilterPtr = nullptr;
        if (repPipe != nullptr) {
            if (!attColorFormats.Reserve(repPipe->colorTargets.Size())) {
                return Result<PackageWarmupReport>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "attachment filter alloc failed", 7));
            }
            for (size_t ci = 0; ci < repPipe->colorTargets.Size(); ++ci) {
                (void)attColorFormats.TryPushBack(repPipe->colorTargets[ci].format);
            }
            attFilter.colorFormats = Span<const rhi::Format>(attColorFormats.Data(), attColorFormats.Size());
            attFilter.depthFormat = repPipe->depthStencil.format;
            attFilter.sampleCount = repPipe->sampleCount;
            attFilterPtr = &attFilter;
        }

        Array<uint32_t> legalUseIndices(m_allocator);
        const Result<size_t> sel = manifest.SelectLegalCandidatesForUse(
                m_allocator, lu.source, lu.materialId, lu.passId,
                lu.tier == WarmupTier::Scene ? activeSceneId : StringView{},
                lu.orientation, deviceLimits, legalUseIndices, outDiag, attFilterPtr);
        if (sel.IsErr()) {
            if (isOptional) {
                ++report.optionalPipelinesSkipped;
                continue;
            }
            ++report.failed;
            report.firstError = sel.Code();
            report.firstPackageError = ShaderPackageErrorCode::Device;
            if (outReport != nullptr) *outReport = report;
            return Result<PackageWarmupReport>::Failure(sel.GetError());
        }

        // Pick the highest legal k candidate (legalUseIndices[0]).
        // CRITICAL (SHADER_PACKAGE.md §5): If driver creation fails on a legal candidate,
        // MUST report shader_device error (NEVER silently mask driver failure by falling back to lower k!).
        const PipelineUseV2* chosenUse = manifest.Use(legalUseIndices[0]);
        const PipelineRecordV2* pipe = manifest.Pipeline(chosenUse->pipelineIndex);
        const ProgramRecordV2* prog = manifest.Program(pipe->programIndex);

        const double tMod0 = nowUs != nullptr ? nowUs() : 0.0;
        const Result<AcquiredShader> vsAcq = AcquireVariantInternal(prog->vsKey.View(), rhi::ShaderStage::Vertex, false);
        const Result<AcquiredShader> fsAcq =
                vsAcq.IsOk() ? AcquireVariantInternal(prog->fsKey.View(), rhi::ShaderStage::Fragment, false)
                             : Result<AcquiredShader>::Failure(vsAcq.GetError());
        const double tMod1 = nowUs != nullptr ? nowUs() : 0.0;
        if (tMod1 >= tMod0) {
            report.timings.moduleCreateUs += (tMod1 - tMod0);
        }

        if (vsAcq.IsErr() || fsAcq.IsErr()) {
            const Error err = vsAcq.IsErr() ? vsAcq.GetError() : fsAcq.GetError();
            if (isOptional) {
                ++report.optionalPipelinesSkipped;
                continue;
            }
            ++report.failed;
            report.firstError = err.code;
            report.firstPackageError = ShaderPackageErrorCode::Device;
            if (outDiag != nullptr) {
                outDiag->code = report.firstPackageError;
                outDiag->errorCode = report.firstError;
                outDiag->tableIndex = chosenUse->pipelineIndex;
            }
            if (outReport != nullptr) *outReport = report;
            return Result<PackageWarmupReport>::Failure(err);
        }
        report.modulesCreated += (!vsAcq.Value().fromCache ? 1u : 0u) + (!fsAcq.Value().fromCache ? 1u : 0u);
        report.modulesCached += (vsAcq.Value().fromCache ? 1u : 0u) + (fsAcq.Value().fromCache ? 1u : 0u);

        PreparedPipelineProgramDesc prepared{};
        const Result<void> builtDesc =
                manifest.BuildRhiPipelineProgramDesc(m_allocator, chosenUse->pipelineIndex, prepared, outDiag);
        if (builtDesc.IsErr()) {
            if (isOptional) {
                ++report.optionalPipelinesSkipped;
                continue;
            }
            ++report.failed;
            report.firstError = builtDesc.Code();
            report.firstPackageError = ShaderPackageErrorCode::Pipeline;
            if (outReport != nullptr) *outReport = report;
            return Result<PackageWarmupReport>::Failure(builtDesc.GetError());
        }

        const Result<rhi::PipelineLayoutHandle> layoutRes =
                sink.resolveLayout(sink.context, manifest, chosenUse->pipelineIndex);
        if (layoutRes.IsErr()) {
            if (isOptional) {
                ++report.optionalPipelinesSkipped;
                continue;
            }
            ++report.failed;
            report.firstError = layoutRes.Code();
            report.firstPackageError = ShaderPackageErrorCode::Device;
            if (outDiag != nullptr) {
                outDiag->code = report.firstPackageError;
                outDiag->errorCode = report.firstError;
                outDiag->tableIndex = chosenUse->pipelineIndex;
            }
            if (outReport != nullptr) *outReport = report;
            return Result<PackageWarmupReport>::Failure(layoutRes.GetError());
        }

        rhi::RenderPipelineDesc rhiDesc{};
        rhiDesc.label = chosenUse->materialId.View();
        rhiDesc.layout = layoutRes.Value();
        rhiDesc.vertexShader = vsAcq.Value().handle;
        rhiDesc.fragmentShader = fsAcq.Value().handle;
        rhiDesc.vertexLayout.buffers =
                Span<const rhi::VertexBufferLayout>(pipe->vertexBuffers.Data(), pipe->vertexBuffers.Size());
        rhiDesc.vertexLayout.attributes =
                Span<const rhi::VertexAttribute>(prepared.vertexAttributes.Data(), prepared.vertexAttributes.Size());
        rhiDesc.primitive = pipe->primitive;
        rhiDesc.depthStencil = pipe->depthStencil;
        rhiDesc.colorTargets =
                Span<const rhi::ColorTargetState>(pipe->colorTargets.Data(), pipe->colorTargets.Size());
        rhiDesc.sampleCount = pipe->sampleCount;
        rhiDesc.programDesc = &prepared.programDesc;

        const double tPso0 = nowUs != nullptr ? nowUs() : 0.0;
        const Result<PipelineSinkResult> psoRes =
                sink.getOrCreatePipeline(sink.context, manifest, chosenUse->pipelineIndex, rhiDesc, lease);
        const double tPso1 = nowUs != nullptr ? nowUs() : 0.0;
        if (psoRes.IsErr()) {
            if (isOptional) {
                ++report.optionalPipelinesSkipped;
                continue;
            }
            ++report.failed;
            report.firstError = psoRes.Code();
            report.firstPackageError = ShaderPackageErrorCode::Device;
            if (outDiag != nullptr) {
                outDiag->code = ShaderPackageErrorCode::Device;
                outDiag->errorCode = psoRes.Code();
                outDiag->tableIndex = chosenUse->pipelineIndex;
            }
            if (outReport != nullptr) *outReport = report;
            return Result<PackageWarmupReport>::Failure(
                    Error{psoRes.Code(), StringView("shader_device"),
                          StringView("driver pipeline creation failed for legal candidate"),
                          static_cast<uint32_t>(chosenUse->pipelineIndex + 1u)});
        }

        const double psoElapsed = (psoRes.Value().createUs > 0.0)
                                          ? psoRes.Value().createUs
                                          : ((tPso1 >= tPso0) ? (tPso1 - tPso0) : 0.0);
        report.timings.programLinkUs += psoElapsed;
        if (psoRes.Value().fromCache) {
            ++report.pipelinesCached;
        } else {
            ++report.pipelinesCreated;
        }

        bool programSeen = false;
        for (size_t si = 0; si < seenProgramIndices.Size(); ++si) {
            if (seenProgramIndices[si] == pipe->programIndex) {
                programSeen = true;
                break;
            }
        }
        if (!programSeen) {
            if (seenProgramIndices.Reserve(seenProgramIndices.Size() + 1u)) {
                (void)seenProgramIndices.TryPushBack(pipe->programIndex);
            }
        }

        if (isOptional) {
            ++report.optionalPipelinesReady;
        } else if (lu.source == PipelineUseSource::Builtin) {
            ++report.builtinPipelinesReady;
        } else {
            ++report.projectPipelinesReady;
        }
    }

    report.distinctPrograms = static_cast<uint32_t>(seenProgramIndices.Size());
    const double totalEndUs = nowUs != nullptr ? nowUs() : 0.0;
    report.timings.fullPsoReadyUs = (totalEndUs >= totalStartUs) ? (totalEndUs - totalStartUs) : 0.0;

    if (outReport != nullptr) {
        *outReport = report;
    }
    return Result<PackageWarmupReport>::Success(report);
}

} // namespace nova::shader
