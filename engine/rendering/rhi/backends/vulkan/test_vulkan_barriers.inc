// Compile-only checks of the private Vulkan mapping. The SDK-free startup test
// can still be built directly on hosts without a Vulkan SDK.
constexpr bool CheckEmptyBarrierScopes() {
    BarrierScope src{}, dst{};
    return src.Map(PipelineStage::None, AccessFlags::None, true) &&
           dst.Map(PipelineStage::None, AccessFlags::None, false) && !src.stages && !dst.stages &&
           src.legacyStages == VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT &&
           dst.legacyStages == VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT &&
           !src.Map(PipelineStage::None, AccessFlags::MemoryWrite, true) &&
           !dst.Map(PipelineStage::None, AccessFlags::MemoryRead, false);
}
constexpr bool CheckShaderBarrierScopes() {
    BarrierScope scope{};
    constexpr auto shader = PipelineStage::FragmentShader;
    if (!scope.Map(shader, AccessFlags::SampledTextureRead, false) ||
        scope.access != VK_ACCESS_2_SHADER_SAMPLED_READ_BIT || scope.legacyAccess != VK_ACCESS_SHADER_READ_BIT)
        return false;
    if (!scope.Map(shader, AccessFlags::StorageRead, true) || scope.access != VK_ACCESS_2_SHADER_STORAGE_READ_BIT ||
        scope.legacyAccess != VK_ACCESS_SHADER_READ_BIT)
        return false;
    return scope.Map(shader, AccessFlags::StorageWrite, true) && scope.access == VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT &&
           scope.legacyAccess == VK_ACCESS_SHADER_WRITE_BIT;
}
constexpr bool CheckBarrierStageMasks() {
    BarrierScope scope{};
    if (!scope.Map(PipelineStage::DepthStencilAttachment, AccessFlags::DepthStencilWrite, true) ||
        scope.stages != (VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT) ||
        scope.legacyStages != (VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT))
        return false;
    return scope.Map(PipelineStage::AllCommands, AllReadAccess() | AllWriteAccess(), false) &&
           scope.stages == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT &&
           scope.legacyStages == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
}
constexpr bool CheckUnknownBarrierBits() {
    BarrierScope scope{};
    constexpr auto stage = PipelineStage::Transfer;
    constexpr auto access = AccessFlags::TransferWrite;
    for (u32 i = 0; i < 64; ++i) {
        const u64 bit = UINT64_C(1) << i;
        if (!(bit & static_cast<u64>(PipelineStage::AllCommands)) &&
            scope.Map(stage | static_cast<PipelineStage>(bit), access, true))
            return false;
        if (!(bit & static_cast<u64>(AllReadAccess() | AllWriteAccess())) &&
            scope.Map(stage, access | static_cast<AccessFlags>(bit), false))
            return false;
    }
    return true;
}
static_assert(CheckEmptyBarrierScopes());
static_assert(CheckShaderBarrierScopes());
static_assert(CheckBarrierStageMasks());
static_assert(CheckUnknownBarrierBits());

constexpr bool TestRepeatedUploadRead() {
    Barrier b{};
    b.oldLayout = ResourceLayout::CopyDst;
    b.newLayout = ResourceLayout::ShaderReadOnly;
    b.srcStageMask = PipelineStage::Transfer;
    b.srcAccessMask = AccessFlags::TransferWrite;
    b.dstStageMask = PipelineStage::AllCommands;
    b.dstAccessMask = AccessFlags::MemoryRead;
    constexpr auto read = ResourceLayout::ShaderReadOnly;
    if (!RepeatedUploadRead(false, true, true, read, b) || RepeatedUploadRead(true, true, true, read, b) ||
        RepeatedUploadRead(false, false, true, read, b) || RepeatedUploadRead(false, true, false, read, b) ||
        RepeatedUploadRead(false, true, true, ResourceLayout::ColorAttachment, b))
        return false;
    Barrier missingSrc = b;
    missingSrc.srcStageMask = PipelineStage::TopOfPipe;
    missingSrc.srcAccessMask = AccessFlags::None;
    if (RepeatedUploadRead(false, true, true, read, missingSrc))
        return false;
    b.dstAccessMask = AccessFlags::MemoryWrite;
    return !RepeatedUploadRead(false, true, true, read, b);
}
static_assert(TestRepeatedUploadRead());
