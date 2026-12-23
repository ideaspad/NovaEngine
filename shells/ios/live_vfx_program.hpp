#pragma once

#include "resources/descriptors.hpp"
#include "shader/shader_artifact.hpp"

namespace nova::ios_host {

template <class Device>
[[nodiscard]] Result<void> ConfigureBurst(Device& device, AllocatorContext allocator, Span<const uint8_t> bytes,
                                          uint32_t minimum, uint32_t msl, bool indirect) {
    shader::BundleLoadOptions options{};
    options.expectedBackend = rhi::BackendType::Metal;
    options.metalMinIosVersion = minimum;
    options.metalMslVersion = msl;
    shader::ShaderArtifactBundle bundle;
    const auto loaded = bundle.LoadFromBytes(allocator, bytes, options);
    if (!loaded) return loaded.GetError();
    if (bundle.VariantCount() != 3 || bundle.Version() != shader::kMetalBundleVersion) {
        return Error{ErrorCode::IncompatibleContent, "iOS.Burst", "expected three NVSH v2 entries"};
    }
    rhi::ShaderModuleDesc cs{}, vs{}, fs{};
    for (size_t i = 0; i < bundle.VariantCount(); ++i) {
        const auto& stage = *bundle.Entry(i);
        auto& desc = stage.stage == rhi::ShaderStage::Compute ? cs :
                     stage.stage == rhi::ShaderStage::Vertex ? vs : fs;
        const StringView wanted = stage.stage == rhi::ShaderStage::Compute ? StringView("nova_burstComputeV2") :
                                  stage.stage == rhi::ShaderStage::Vertex ? StringView("nova_burstVertex") :
                                                                            StringView("nova_burstFragment");
        if (desc.stage != rhi::ShaderStage::None || wanted != stage.entryPoint) {
            return Error{ErrorCode::IncompatibleContent, "iOS.Burst", "wrong or duplicate Metal entry"};
        }
        desc.stage = stage.stage;
        desc.entryPoint = stage.entryPoint;
        desc.source = StringView(reinterpret_cast<const char*>(stage.payload.Data()), stage.payload.Size());
        desc.metalBindings = stage.metalBindings;
        desc.payloadDigest = {stage.payloadSha256.bytes, sizeof(stage.payloadSha256.bytes)};
    }
    return device.ConfigureComputeDraw(cs, vs, fs, indirect);
}

} // namespace nova::ios_host
