#include "device/rhi_types.hpp"

namespace nova::rhi {

const char* FeatureName(Feature feature) noexcept {
    switch (feature) {
        case Feature::None: return "None";
        case Feature::Compute: return "Compute";
        case Feature::StorageBuffer: return "StorageBuffer";
        case Feature::StorageTexture: return "StorageTexture";
        case Feature::PushConstants: return "PushConstants";
        case Feature::BaseVertexFirstInst: return "BaseVertexFirstInst";
        case Feature::TimestampQuery: return "TimestampQuery";
        case Feature::OcclusionQuery: return "OcclusionQuery";
        case Feature::PipelineStatistics: return "PipelineStatistics";
        case Feature::TextureCompressionBC: return "TextureCompressionBC";
        case Feature::TextureCompressionETC2: return "TextureCompressionETC2";
        case Feature::TextureCompressionASTC: return "TextureCompressionASTC";
        case Feature::ShaderFloat16: return "ShaderFloat16";
        case Feature::Bindless: return "Bindless";
        case Feature::MultiDrawIndirect: return "MultiDrawIndirect";
        case Feature::IndirectDrawCount: return "IndirectDrawCount";
        case Feature::AsyncCompute: return "AsyncCompute";
        case Feature::DedicatedTransferQueue: return "DedicatedTransferQueue";
        case Feature::ResourceAliasing: return "ResourceAliasing";
        case Feature::Subgroup: return "Subgroup";
        case Feature::MeshShader: return "MeshShader";
        case Feature::RayTracing: return "RayTracing";
        case Feature::RayQuery: return "RayQuery";
        case Feature::VariableRateShading: return "VariableRateShading";
    }
    return "Unknown";
}

u32 AppendFeatureNames(Feature set, const char** outNames, u32 capacity) noexcept {
    if (outNames == nullptr) {
        return 0;
    }
    u32 count = 0;
    const u64 bits = static_cast<u64>(set);
    for (u32 bit = 0; bit < 23; ++bit) {
        const u64 mask = UINT64_C(1) << bit;
        if ((bits & mask) != 0 && count < capacity) {
            outNames[count++] = FeatureName(static_cast<Feature>(mask));
        }
    }
    return count;
}

} // namespace nova::rhi
