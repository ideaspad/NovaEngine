#include "shader/shader.hpp"

int main() {
    const uint8_t sample[] = {0x6eu, 0x6fu, 0x76u, 0x61u};
    const nova::shader::Digest32 d = nova::shader::ComputeSha256(nova::Span<const uint8_t>(sample, sizeof(sample)));
    const uint64_t h = nova::shader::ComputeCanonicalVariantHash64(
            nova::StringView("sprite"), nova::StringView("v0"), nova::StringView("fragmentMain"),
            nova::rhi::ShaderStage::Fragment, nova::rhi::BackendType::Vulkan,
            nova::shader::ShaderPayloadFormat::Spirv13, nova::shader::ShaderSurfaceKind::Direct, d, d);
    nova::rhi::BackendType parsed = nova::rhi::BackendType::Null;
    const bool ok = nova::shader::ParseBackendTypeName(nova::StringView("Vulkan"), parsed) &&
                    parsed == nova::rhi::BackendType::Vulkan && h != 0 && !d.IsZero();
    return ok ? 0 : 1;
}
