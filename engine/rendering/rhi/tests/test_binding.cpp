#include <string.h>
#include <utility>

#include "test_harness.hpp"

namespace nova::rhi::test {

namespace {

[[nodiscard]] Result<Unique<NullDevice>> MakeDevice(AllocatorContext allocator) {
    DeviceDesc desc;
    desc.uploadRingBytes = 4096;
    return NullDevice::Create(allocator, desc);
}

[[nodiscard]] bool ContainsText(StringView haystack, const char* needle) {
    const size_t needleLength = strlen(needle);
    if (needleLength > haystack.Size()) {
        return false;
    }
    for (size_t i = 0; i + needleLength <= haystack.Size(); ++i) {
        if (memcmp(haystack.Data() + i, needle, needleLength) == 0) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] BackendBindingRemap CloneRemap(const BackendBindingRemap& source, AllocatorContext allocator) {
    BackendBindingRemap copy;
    copy.layoutHash = source.layoutHash;
    copy.group = source.group;
    copy.textureUnitsUsed = source.textureUnitsUsed;
    copy.uniformBlocksUsed = source.uniformBlocksUsed;
    copy.flattenedSlotsUsed = source.flattenedSlotsUsed;
    copy.bindings = Array<RemapBinding>(allocator);
    (void)copy.bindings.Reserve(source.bindings.Size());
    for (size_t i = 0; i < source.bindings.Size(); ++i) {
        (void)copy.bindings.TryPushBack(*source.bindings.TryGet(i));
    }
    return copy;
}

[[nodiscard]] Result<PipelineLayoutHandle> CreateEmptyPipelineLayout(IDevice& device) {
    PipelineLayoutDesc desc;
    desc.layouts = Span<const BindGroupLayoutHandle>();
    return device.CreatePipelineLayout(desc);
}

[[nodiscard]] Result<PipelineLayoutHandle> CreateEmptyPipelineLayoutFromArray(
        IDevice& device, const BindGroupLayoutHandle* layouts, size_t count) {
    PipelineLayoutDesc desc;
    desc.layouts = Span<const BindGroupLayoutHandle>(layouts, count);
    return device.CreatePipelineLayout(desc);
}

void Bind01LayoutAndRemapValidation(TestContext& context) {
    TestAllocator allocator;
    const Limits limits;
    NormalizedBindGroupLayoutDesc normalized;
    normalized.entries = Array<BindingLayoutEntry>(allocator.Context());
    String diagnostic(allocator.Context());
    BindingLayoutEntry unordered[3];
    unordered[0].binding = 4;
    unordered[0].type = BindingType::Sampler;
    unordered[0].visibility = ShaderStage::Fragment;
    unordered[1].binding = 0;
    unordered[1].type = BindingType::UniformBuffer;
    unordered[1].visibility = ShaderStage::Vertex | ShaderStage::Fragment;
    unordered[2].binding = 2;
    unordered[2].type = BindingType::SampledTexture;
    unordered[2].visibility = ShaderStage::Fragment;
    BindGroupLayoutDesc desc;
    desc.label = StringView("material-layout");
    desc.group = 2;
    desc.entries = Span<const BindingLayoutEntry>(unordered, 3);
    NOVA_CHECK(context, ValidateAndNormalizeBindGroupLayout(desc, limits, normalized, &diagnostic).IsOk());
    NOVA_CHECK(context, normalized.group == 2 && normalized.entries.Size() == 3 && normalized.hash != 0);
    NOVA_CHECK(context, normalized.entries.TryGet(0)->binding == 0 &&
                               normalized.entries.TryGet(1)->binding == 2 &&
                               normalized.entries.TryGet(2)->binding == 4);
    BindingLayoutEntry ordered[3] = {unordered[1], unordered[2], unordered[0]};
    NormalizedBindGroupLayoutDesc normalizedOrdered;
    normalizedOrdered.entries = Array<BindingLayoutEntry>(allocator.Context());
    desc.label = StringView("different label");
    desc.entries = Span<const BindingLayoutEntry>(ordered, 3);
    NOVA_CHECK(context, ValidateAndNormalizeBindGroupLayout(desc, limits, normalizedOrdered, &diagnostic).IsOk());
    NOVA_CHECK(context, normalizedOrdered.hash == normalized.hash);
    BindingLayoutEntry changed[3] = {unordered[1], unordered[2], unordered[0]};
    changed[1].visibility = ShaderStage::Vertex;
    NormalizedBindGroupLayoutDesc normalizedChanged;
    normalizedChanged.entries = Array<BindingLayoutEntry>(allocator.Context());
    desc.entries = Span<const BindingLayoutEntry>(changed, 3);
    NOVA_CHECK(context, ValidateAndNormalizeBindGroupLayout(desc, limits, normalizedChanged, &diagnostic).IsOk());
    NOVA_CHECK(context, normalizedChanged.hash != normalized.hash);
    NOVA_CHECK(context, StringView(BindingGroupName(0)) == StringView("Global/Frame"));
    NOVA_CHECK(context, StringView(BindingGroupName(1)) == StringView("Pass"));
    NOVA_CHECK(context, StringView(BindingGroupName(2)) == StringView("Material"));
    NOVA_CHECK(context, StringView(BindingGroupName(3)) == StringView("Draw/Object"));
    NOVA_CHECK(context, StringView(BindingGroupName(4)) == StringView("Extra"));

    // Four default frequency groups validate; out-of-range group / slot fails.
    for (u32 group = 0; group < 4; ++group) {
        BindingLayoutEntry entry;
        entry.binding = 0;
        entry.type = BindingType::UniformBuffer;
        entry.visibility = ShaderStage::Vertex | ShaderStage::Fragment;
        BindGroupLayoutDesc groupDesc;
        groupDesc.group = group;
        groupDesc.entries = Span<const BindingLayoutEntry>(&entry, 1);
        NormalizedBindGroupLayoutDesc groupNormalized;
        groupNormalized.entries = Array<BindingLayoutEntry>(allocator.Context());
        NOVA_CHECK(context, ValidateAndNormalizeBindGroupLayout(groupDesc, limits, groupNormalized, &diagnostic).IsOk());
    }
    BindingLayoutEntry duplicate[2];
    duplicate[0].binding = 3;
    duplicate[0].type = BindingType::UniformBuffer;
    duplicate[0].visibility = ShaderStage::Vertex;
    duplicate[1].binding = 3;
    duplicate[1].type = BindingType::Sampler;
    duplicate[1].visibility = ShaderStage::Fragment;
    desc.group = 0;
    desc.entries = Span<const BindingLayoutEntry>(duplicate, 2);
    String diag2(allocator.Context());
    const Result<void> duplicateResult =
            ValidateAndNormalizeBindGroupLayout(desc, limits, normalized, &diag2);
    NOVA_CHECK(context, duplicateResult.IsErr() && duplicateResult.Code() == ErrorCode::AlreadyExists);
    NOVA_CHECK(context, ContainsText(diag2.View(), "duplicate binding slot"));
    BindingLayoutEntry one = duplicate[0];
    desc.entries = Span<const BindingLayoutEntry>(&one, 1);
    desc.group = 4;
    NOVA_CHECK(context, ValidateAndNormalizeBindGroupLayout(desc, limits, normalized, &diagnostic).IsErr());
    desc.group = 0;
    one.binding = 16;
    NOVA_CHECK(context, ValidateAndNormalizeBindGroupLayout(desc, limits, normalized, &diagnostic).Code() ==
                               ErrorCode::OutOfCapacity);
    one.binding = 0;
    one.visibility = ShaderStage::None;
    NOVA_CHECK(context, ValidateAndNormalizeBindGroupLayout(desc, limits, normalized, &diagnostic).IsErr());
    one.visibility = ShaderStage::Vertex;
    one.count = 0;
    NOVA_CHECK(context, ValidateAndNormalizeBindGroupLayout(desc, limits, normalized, &diagnostic).IsErr());
    one.count = 1;
    one.type = static_cast<BindingType>(99);
    NOVA_CHECK(context, ValidateAndNormalizeBindGroupLayout(desc, limits, normalized, &diagnostic).Code() ==
                               ErrorCode::UnsupportedPlatform);
    one.type = BindingType::StorageBuffer;
    NOVA_CHECK(context, ValidateAndNormalizeBindGroupLayout(desc, limits, normalized, &diagnostic).Code() ==
                               ErrorCode::UnsupportedPlatform);
    BindingLayoutEntry many[17] = {};
    for (u32 i = 0; i < 17; ++i) {
        many[i].binding = i;
        many[i].type = BindingType::UniformBuffer;
        many[i].visibility = ShaderStage::Vertex;
    }
    desc.entries = Span<const BindingLayoutEntry>(many, 17);
    NOVA_CHECK(context, ValidateAndNormalizeBindGroupLayout(desc, limits, normalized, &diagnostic).IsErr());

    // Remap generation and validation.
    BindingLayoutEntry remapEntries[4];
    remapEntries[0].binding = 0;
    remapEntries[0].type = BindingType::UniformBuffer;
    remapEntries[0].visibility = ShaderStage::Vertex | ShaderStage::Fragment;
    remapEntries[1].binding = 1;
    remapEntries[1].type = BindingType::SampledTexture;
    remapEntries[1].visibility = ShaderStage::Fragment;
    remapEntries[2].binding = 2;
    remapEntries[2].type = BindingType::Sampler;
    remapEntries[2].visibility = ShaderStage::Fragment;
    remapEntries[3].binding = 3;
    remapEntries[3].type = BindingType::SampledTexture;
    remapEntries[3].visibility = ShaderStage::Fragment;
    BindGroupLayoutDesc remapDesc;
    remapDesc.group = 0;
    remapDesc.entries = Span<const BindingLayoutEntry>(remapEntries, 4);
    NormalizedBindGroupLayoutDesc remapLayout;
    remapLayout.entries = Array<BindingLayoutEntry>(allocator.Context());
    NOVA_CHECK(context, ValidateAndNormalizeBindGroupLayout(remapDesc, limits, remapLayout, &diagnostic).IsOk());
    BackendBindingRemap remap;
    remap.bindings = Array<RemapBinding>(allocator.Context());
    String remapDiag(allocator.Context());
    NOVA_CHECK(context, BuildBackendBindingRemap(remapLayout, limits, remap, &remapDiag).IsOk());
    NOVA_CHECK(context, remap.layoutHash == remapLayout.hash && remap.group == 0 &&
                               remap.flattenedSlotsUsed == 4 && remap.textureUnitsUsed == 3 &&
                               remap.uniformBlocksUsed == 1);
    NOVA_CHECK(context, remap.bindings.TryGet(0)->uniformBlock == 0 &&
                               remap.bindings.TryGet(1)->usesTextureUnit &&
                               remap.bindings.TryGet(1)->textureUnit == 0 &&
                               remap.bindings.TryGet(2)->usesTextureUnit &&
                               remap.bindings.TryGet(2)->textureUnit == 1 &&
                               remap.bindings.TryGet(3)->textureUnit == 2);
    NOVA_CHECK(context, ValidateBackendBindingRemap(remap, remapLayout, &remapDiag).IsOk());

    BackendBindingRemap conflict = CloneRemap(remap, allocator.Context());
    conflict.bindings.TryGet(1)->flattenedSlot = conflict.bindings.TryGet(0)->flattenedSlot;
    String conflictDiag(allocator.Context());
    const Result<void> conflictResult = ValidateBackendBindingRemap(conflict, remapLayout, &conflictDiag);
    NOVA_CHECK(context, conflictResult.IsErr() && conflictResult.Code() == ErrorCode::AlreadyExists);
    NOVA_CHECK(context, ContainsText(conflictDiag.View(), "slot conflict"));
    BackendBindingRemap typeMismatch = CloneRemap(remap, allocator.Context());
    typeMismatch.bindings.TryGet(1)->type = BindingType::Sampler;
    String typeDiag(allocator.Context());
    const Result<void> typeResult = ValidateBackendBindingRemap(typeMismatch, remapLayout, &typeDiag);
    NOVA_CHECK(context, typeResult.IsErr() && typeResult.Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(context, ContainsText(typeDiag.View(), "type mismatch"));
    BackendBindingRemap hashMismatch = CloneRemap(remap, allocator.Context());
    hashMismatch.layoutHash ^= 1u;
    String hashDiag(allocator.Context());
    const Result<void> hashResult = ValidateBackendBindingRemap(hashMismatch, remapLayout, &hashDiag);
    NOVA_CHECK(context, hashResult.IsErr() && hashResult.Code() == ErrorCode::VersionMismatch);
    NOVA_CHECK(context, ContainsText(hashDiag.View(), "layout hash"));
    BackendBindingRemap groupMismatch = CloneRemap(remap, allocator.Context());
    groupMismatch.group = 1;
    NOVA_CHECK(context, ValidateBackendBindingRemap(groupMismatch, remapLayout, &remapDiag).IsErr());

    BindingLayoutEntry tooManyTextures[9] = {};
    for (u32 i = 0; i < 9; ++i) {
        tooManyTextures[i].binding = i;
        tooManyTextures[i].type = BindingType::SampledTexture;
        tooManyTextures[i].visibility = ShaderStage::Fragment;
    }
    BindGroupLayoutDesc textureDesc;
    textureDesc.group = 0;
    textureDesc.entries = Span<const BindingLayoutEntry>(tooManyTextures, 9);
    NormalizedBindGroupLayoutDesc textureLayout;
    textureLayout.entries = Array<BindingLayoutEntry>(allocator.Context());
    NOVA_CHECK(context, ValidateAndNormalizeBindGroupLayout(textureDesc, limits, textureLayout, &diagnostic).IsOk());
    BackendBindingRemap textureRemap;
    textureRemap.bindings = Array<RemapBinding>(allocator.Context());
    String textureDiag(allocator.Context());
    const Result<void> textureResult = BuildBackendBindingRemap(textureLayout, limits, textureRemap, &textureDiag);
    NOVA_CHECK(context, textureResult.IsErr() && textureResult.Code() == ErrorCode::OutOfCapacity);
    NOVA_CHECK(context, ContainsText(textureDiag.View(), "limit"));
}

void Bind02ImmutableBindGroups(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        BufferDesc bufferDesc;
        bufferDesc.usage = BufferUsage::Uniform | BufferUsage::CopyDst;
        bufferDesc.size = 512;
        const Result<BufferHandle> buffer = device->CreateBuffer(bufferDesc);
        TextureDesc textureDesc = ColorTextureDesc(16, 16, Format::RGBA8Unorm,
                                                   TextureUsage::Sampled | TextureUsage::CopyDst);
        const Result<TextureHandle> texture = device->CreateTexture(textureDesc);
        NOVA_CHECK(context, buffer.IsOk() && texture.IsOk());
        if (buffer.IsErr() || texture.IsErr()) {
            return;
        }
        TextureViewDesc viewDesc;
        const Result<TextureViewHandle> view = device->CreateTextureView(texture.Value(), viewDesc);
        SamplerDesc samplerDesc;
        const Result<SamplerHandle> sampler = device->CreateSampler(samplerDesc);
        NOVA_CHECK(context, view.IsOk() && sampler.IsOk());
        if (view.IsErr() || sampler.IsErr()) {
            return;
        }
        BindingLayoutEntry layoutEntries[3];
        layoutEntries[0].binding = 0;
        layoutEntries[0].type = BindingType::UniformBuffer;
        layoutEntries[0].visibility = ShaderStage::Vertex | ShaderStage::Fragment;
        layoutEntries[1].binding = 1;
        layoutEntries[1].type = BindingType::SampledTexture;
        layoutEntries[1].visibility = ShaderStage::Fragment;
        layoutEntries[2].binding = 2;
        layoutEntries[2].type = BindingType::Sampler;
        layoutEntries[2].visibility = ShaderStage::Fragment;
        BindGroupLayoutDesc layoutDesc;
        layoutDesc.label = StringView("bind-layout");
        layoutDesc.group = 2;
        layoutDesc.entries = Span<const BindingLayoutEntry>(layoutEntries, 3);
        const Result<BindGroupLayoutHandle> layout = device->CreateBindGroupLayout(layoutDesc);
        NOVA_CHECK(context, layout.IsOk());
        if (layout.IsErr()) {
            return;
        }
        BindGroupEntry entries[3];
        entries[0].binding = 0;
        entries[0].resource = BindGroupResource::FromBuffer(buffer.Value(), 0, UINT64_MAX);
        entries[1].binding = 1;
        entries[1].resource = BindGroupResource::FromTextureView(view.Value());
        entries[2].binding = 2;
        entries[2].resource = BindGroupResource::FromSampler(sampler.Value());
        BindGroupDesc groupDesc;
        groupDesc.label = StringView("material-group");
        groupDesc.layout = layout.Value();
        groupDesc.entries = Span<const BindGroupEntry>(entries, 3);
        const Result<BindGroupHandle> group = device->CreateBindGroup(groupDesc);
        NOVA_CHECK(context, group.IsOk());
        if (group.IsErr()) {
            return;
        }
        const Result<u32> groupIndex = device->GetBindGroupGroup(group.Value());
        const Result<BindGroupLayoutHandle> groupLayout = device->GetBindGroupLayoutHandle(group.Value());
        const Result<const Array<NormalizedBindGroupEntry>*> storedEntries =
                device->GetBindGroupEntries(group.Value());
        NOVA_CHECK(context, groupIndex.IsOk() && groupIndex.Value() == 2);
        NOVA_CHECK(context, groupLayout.IsOk() && groupLayout.Value() == layout.Value());
        NOVA_CHECK(context, storedEntries.IsOk() && storedEntries.Value()->Size() == 3 &&
                                   storedEntries.Value()->TryGet(0)->resource.size == 512);

        // Binding type mismatch and entry structure rejections.
        BindGroupEntry wrongKind[3] = {entries[0], entries[1], entries[2]};
        wrongKind[1].resource = BindGroupResource::FromBuffer(buffer.Value(), 0, 64);
        BindGroupDesc badDesc = groupDesc;
        badDesc.entries = Span<const BindGroupEntry>(wrongKind, 3);
        const Result<BindGroupHandle> typeMismatch = device->CreateBindGroup(badDesc);
        NOVA_CHECK(context, typeMismatch.IsErr() && typeMismatch.Code() == ErrorCode::InvalidArgument);
        wrongKind[1] = entries[1];
        wrongKind[0].resource = BindGroupResource::FromTextureView(view.Value());
        NOVA_CHECK(context, device->CreateBindGroup(badDesc).IsErr());
        wrongKind[0] = entries[0];
        wrongKind[2].resource = BindGroupResource::FromTextureView(view.Value());
        NOVA_CHECK(context, device->CreateBindGroup(badDesc).IsErr());
        badDesc.entries = Span<const BindGroupEntry>(entries, 2);
        NOVA_CHECK(context, device->CreateBindGroup(badDesc).IsErr());
        BindGroupEntry duplicate[3] = {entries[0], entries[0], entries[2]};
        badDesc.entries = Span<const BindGroupEntry>(duplicate, 3);
        NOVA_CHECK(context, device->CreateBindGroup(badDesc).Code() == ErrorCode::AlreadyExists);
        BindGroupEntry unknownBinding[3] = {entries[0], entries[1], entries[2]};
        unknownBinding[0].binding = 9;
        badDesc.entries = Span<const BindGroupEntry>(unknownBinding, 3);
        NOVA_CHECK(context, device->CreateBindGroup(badDesc).IsErr());

        BindGroupEntry ranged[3] = {entries[0], entries[1], entries[2]};
        ranged[0].resource = BindGroupResource::FromBuffer(buffer.Value(), 4, UINT64_MAX);
        badDesc.entries = Span<const BindGroupEntry>(ranged, 3);
        NOVA_CHECK(context, device->CreateBindGroup(badDesc).Code() == ErrorCode::InvalidAlignment);
        ranged[0].resource = BindGroupResource::FromBuffer(buffer.Value(), 516, 4);
        NOVA_CHECK(context, device->CreateBindGroup(badDesc).IsErr());
        ranged[0].resource = BindGroupResource::FromBuffer(buffer.Value(), 0, 600);
        NOVA_CHECK(context, device->CreateBindGroup(badDesc).IsErr());
        ranged[0].resource = BindGroupResource::FromBuffer(buffer.Value(), 0, 20000);
        NOVA_CHECK(context, device->CreateBindGroup(badDesc).Code() == ErrorCode::OutOfCapacity);
        ranged[0].resource = BindGroupResource::FromBuffer(buffer.Value(), 0, UINT64_MAX);

        TextureDesc copyOnlyDesc = ColorTextureDesc(16, 16, Format::RGBA8Unorm, TextureUsage::CopyDst);
        const Result<TextureHandle> copyOnlyTexture = device->CreateTexture(copyOnlyDesc);
        NOVA_CHECK(context, copyOnlyTexture.IsOk());
        if (copyOnlyTexture.IsOk()) {
            TextureViewDesc copyViewDesc;
            const Result<TextureViewHandle> copyView =
                    device->CreateTextureView(copyOnlyTexture.Value(), copyViewDesc);
            NOVA_CHECK(context, copyView.IsOk());
            if (copyView.IsOk()) {
                ranged[1].resource = BindGroupResource::FromTextureView(copyView.Value());
                NOVA_CHECK(context, device->CreateBindGroup(badDesc).IsErr());
                NOVA_CHECK(context, device->DestroyTextureView(copyView.Value()).IsOk());
            }
            ranged[1].resource = BindGroupResource::FromTextureView(view.Value());
            NOVA_CHECK(context, device->DestroyTexture(copyOnlyTexture.Value()).IsOk());
        }
        TextureViewDesc staleViewDesc;
        const Result<TextureViewHandle> staleView = device->CreateTextureView(texture.Value(), staleViewDesc);
        NOVA_CHECK(context, staleView.IsOk());
        if (staleView.IsOk()) {
            NOVA_CHECK(context, device->DestroyTextureView(staleView.Value()).IsOk());
            ranged[1].resource = BindGroupResource::FromTextureView(staleView.Value());
            NOVA_CHECK(context, device->CreateBindGroup(badDesc).IsErr());
            ranged[1].resource = BindGroupResource::FromTextureView(view.Value());
        }
        BindGroupLayoutDesc temporaryLayoutDesc = layoutDesc;
        const Result<BindGroupLayoutHandle> staleLayout = device->CreateBindGroupLayout(temporaryLayoutDesc);
        NOVA_CHECK(context, staleLayout.IsOk());
        if (staleLayout.IsOk()) {
            NOVA_CHECK(context, device->DestroyBindGroupLayout(staleLayout.Value()).IsOk());
            BindGroupDesc staleLayoutGroup = groupDesc;
            staleLayoutGroup.layout = staleLayout.Value();
            NOVA_CHECK(context, device->CreateBindGroup(staleLayoutGroup).IsErr());
        }

        // BindGroup keeps references alive; resource destruction is rejected first.
        NOVA_CHECK(context, device->DestroyBuffer(buffer.Value()).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, device->DestroyTextureView(view.Value()).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, device->DestroySampler(sampler.Value()).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, device->DestroyTexture(texture.Value()).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, device->DestroyBindGroup(group.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyBuffer(buffer.Value()).IsOk());
        NOVA_CHECK(context, device->DestroySampler(sampler.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyTextureView(view.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyTexture(texture.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyBindGroupLayout(layout.Value()).IsOk());
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Bind03VertexInputCompilation(TestContext& context) {
    TestAllocator allocator;
    const Limits limits;
    VertexBufferLayout buffers[2];
    buffers[0].slot = 1;
    buffers[0].stride = 16;
    buffers[0].perInstance = true;
    buffers[1].slot = 0;
    buffers[1].stride = 32;
    VertexAttribute attributes[4];
    attributes[0].location = 2;
    attributes[0].bufferSlot = 0;
    attributes[0].format = VertexFormat::Uint8x4;
    attributes[0].offset = 20;
    attributes[1].location = 0;
    attributes[1].bufferSlot = 0;
    attributes[1].format = VertexFormat::Float32x3;
    attributes[1].offset = 0;
    attributes[2].location = 1;
    attributes[2].bufferSlot = 0;
    attributes[2].format = VertexFormat::Float32x2;
    attributes[2].offset = 12;
    attributes[3].location = 3;
    attributes[3].bufferSlot = 1;
    attributes[3].format = VertexFormat::Float32x4;
    attributes[3].offset = 0;
    VertexLayoutDesc layout;
    layout.buffers = Span<const VertexBufferLayout>(buffers, 2);
    layout.attributes = Span<const VertexAttribute>(attributes, 4);
    CompiledVertexLayout compiled;
    String diag(allocator.Context());
    NOVA_CHECK(context, CompileVertexLayout(layout, limits, allocator.Context(), compiled, &diag).IsOk());
    NOVA_CHECK(context, compiled.buffers.Size() == 2 && compiled.attributes.Size() == 4 &&
                               compiled.hash != 0);
    NOVA_CHECK(context, compiled.buffers.TryGet(0)->slot == 0 &&
                               compiled.buffers.TryGet(0)->stride == 32 &&
                               compiled.buffers.TryGet(1)->slot == 1 &&
                               compiled.buffers.TryGet(1)->perInstance);
    for (u32 i = 0; i < 4; ++i) {
        NOVA_CHECK(context, compiled.attributes.TryGet(i)->location == i);
    }
    NOVA_CHECK(context, compiled.attributes.TryGet(0)->componentCount == 3 &&
                               compiled.attributes.TryGet(0)->byteSize == 12 &&
                               compiled.attributes.TryGet(1)->byteSize == 8 &&
                               compiled.attributes.TryGet(2)->byteSize == 4 &&
                               compiled.attributes.TryGet(2)->componentCount == 4 &&
                               compiled.attributes.TryGet(3)->byteSize == 16);
    VertexBufferLayout orderedBuffers[2] = {buffers[1], buffers[0]};
    VertexAttribute orderedAttributes[4] = {attributes[3], attributes[2], attributes[1], attributes[0]};
    VertexLayoutDesc ordered;
    ordered.buffers = Span<const VertexBufferLayout>(orderedBuffers, 2);
    ordered.attributes = Span<const VertexAttribute>(orderedAttributes, 4);
    CompiledVertexLayout compiledOrdered;
    NOVA_CHECK(context, CompileVertexLayout(ordered, limits, allocator.Context(), compiledOrdered, &diag).IsOk());
    NOVA_CHECK(context, compiledOrdered.hash == compiled.hash);
    VertexBufferLayout changedBuffers[2] = {buffers[0], buffers[1]};
    changedBuffers[1].stride = 36;
    VertexAttribute changedAttributes[4] = {attributes[0], attributes[1], attributes[2], attributes[3]};
    changedAttributes[1].offset = 4;
    VertexLayoutDesc changed;
    changed.buffers = Span<const VertexBufferLayout>(changedBuffers, 2);
    changed.attributes = Span<const VertexAttribute>(changedAttributes, 4);
    CompiledVertexLayout compiledChanged;
    NOVA_CHECK(context, CompileVertexLayout(changed, limits, allocator.Context(), compiledChanged, &diag).IsOk());
    NOVA_CHECK(context, compiledChanged.hash != compiled.hash);

    VertexAttribute badAttributes[4] = {attributes[0], attributes[1], attributes[2], attributes[3]};
    badAttributes[1].offset = 28;
    VertexLayoutDesc bad;
    bad.buffers = Span<const VertexBufferLayout>(buffers, 2);
    bad.attributes = Span<const VertexAttribute>(badAttributes, 4);
    CompiledVertexLayout badCompiled;
    const Result<void> outOfBounds = CompileVertexLayout(bad, limits, allocator.Context(), badCompiled, &diag);
    NOVA_CHECK(context, outOfBounds.IsErr() && outOfBounds.Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(context, outOfBounds.GetError().position >= 1);
    badAttributes[1].offset = 0;
    badAttributes[2].location = 0;
    NOVA_CHECK(context, CompileVertexLayout(bad, limits, allocator.Context(), badCompiled, &diag).Code() ==
                               ErrorCode::AlreadyExists);
    badAttributes[2].location = 1;
    badAttributes[0].bufferSlot = 5;
    NOVA_CHECK(context, CompileVertexLayout(bad, limits, allocator.Context(), badCompiled, &diag).Code() ==
                               ErrorCode::NotFound);
    badAttributes[0].bufferSlot = 0;
    badAttributes[0].format = static_cast<VertexFormat>(99);
    NOVA_CHECK(context, CompileVertexLayout(bad, limits, allocator.Context(), badCompiled, &diag).Code() ==
                               ErrorCode::UnsupportedPlatform);
    badAttributes[0].format = VertexFormat::Uint8x4;
    badAttributes[0].location = 16;
    NOVA_CHECK(context, CompileVertexLayout(bad, limits, allocator.Context(), badCompiled, &diag).Code() ==
                               ErrorCode::OutOfCapacity);
    badAttributes[0].location = 2;
    VertexBufferLayout duplicateBuffers[2] = {buffers[0], buffers[1]};
    duplicateBuffers[1].slot = 1;
    bad.buffers = Span<const VertexBufferLayout>(duplicateBuffers, 2);
    bad.attributes = Span<const VertexAttribute>(attributes, 4);
    NOVA_CHECK(context, CompileVertexLayout(bad, limits, allocator.Context(), badCompiled, &diag).Code() ==
                               ErrorCode::AlreadyExists);
    duplicateBuffers[1].slot = 0;
    duplicateBuffers[1].stride = 0;
    NOVA_CHECK(context, CompileVertexLayout(bad, limits, allocator.Context(), badCompiled, &diag).IsErr());

    TestAllocator deviceAllocator;
    auto created = MakeDevice(deviceAllocator.Context());
    NOVA_CHECK(context, created.IsOk());
    if (created.IsErr()) {
        return;
    }
    Unique<NullDevice> device = std::move(created.Value());
    const Result<ShaderModuleHandle> vs = device->CreateShaderModule(ShaderDesc(ShaderStage::Vertex));
    const Result<ShaderModuleHandle> fs = device->CreateShaderModule(ShaderDesc(ShaderStage::Fragment));
    const Result<PipelineLayoutHandle> pipelineLayout = CreateEmptyPipelineLayout(*device);
    NOVA_CHECK(context, vs.IsOk() && fs.IsOk() && pipelineLayout.IsOk());
    if (vs.IsOk() && fs.IsOk() && pipelineLayout.IsOk()) {
        RenderPipelineDesc pipelineDesc;
        pipelineDesc.layout = pipelineLayout.Value();
        pipelineDesc.vertexShader = vs.Value();
        pipelineDesc.fragmentShader = fs.Value();
        pipelineDesc.vertexLayout = ordered;
        ColorTargetState color;
        color.format = Format::RGBA8Unorm;
        pipelineDesc.colorTargets = Span<const ColorTargetState>(&color, 1);
        const Result<RenderPipelineHandle> pipeline = device->CreateRenderPipeline(pipelineDesc);
        NOVA_CHECK(context, pipeline.IsOk());
        if (pipeline.IsOk()) {
            const Result<const RenderPipelineInfo*> info = device->GetRenderPipelineInfo(pipeline.Value());
            NOVA_CHECK(context, info.IsOk() && info.Value()->vertexBuffers.Size() == 2 &&
                                       info.Value()->vertexAttributes.Size() == 4 &&
                                       info.Value()->vertexLayoutHash == compiled.hash);
        }
        RenderPipelineDesc badPipeline = pipelineDesc;
        badPipeline.vertexLayout = bad;
        NOVA_CHECK(context, device->CreateRenderPipeline(badPipeline).IsErr());
    }
    device.Reset();
    NOVA_CHECK(context, deviceAllocator.ActiveBlocks() == 0);
}

void Bind04BlendAndDepthState(TestContext& context) {
    TestAllocator allocator;
    String diag(allocator.Context());
    const Limits limits;
    const PipelineLayoutHandle dummyLayout = MakeHandle<PipelineLayoutTag>(1, 0, 1);
    const ShaderModuleHandle dummyVs = MakeHandle<ShaderModuleTag>(1, 0, 1);
    const ShaderModuleHandle dummyFs = MakeHandle<ShaderModuleTag>(1, 1, 1);
    ColorTargetState target;
    target.format = Format::RGBA8Unorm;
    RenderPipelineDesc desc;
    desc.layout = dummyLayout;
    desc.vertexShader = dummyVs;
    desc.fragmentShader = dummyFs;
    desc.colorTargets = Span<const ColorTargetState>(&target, 1);
    NOVA_CHECK(context, ValidateRenderPipelineState(desc, limits, &diag).IsOk());
    target.blend.enabled = true;
    target.blend.color.srcFactor = BlendFactor::One;
    target.blend.color.dstFactor = BlendFactor::Zero;
    target.blend.color.operation = BlendOp::Add;
    target.blend.alpha = target.blend.color;
    NOVA_CHECK(context, ValidateRenderPipelineState(desc, limits, &diag).IsOk());
    target.blend.color.srcFactor = static_cast<BlendFactor>(99);
    NOVA_CHECK(context, ValidateRenderPipelineState(desc, limits, &diag).Code() ==
                               ErrorCode::UnsupportedPlatform);
    target.blend.color.srcFactor = BlendFactor::One;
    target.blend.alpha.operation = static_cast<BlendOp>(77);
    NOVA_CHECK(context, ValidateRenderPipelineState(desc, limits, &diag).Code() ==
                               ErrorCode::UnsupportedPlatform);
    target.blend.alpha.operation = BlendOp::Add;
    target.writeMask = 0x80;
    NOVA_CHECK(context, ValidateRenderPipelineState(desc, limits, &diag).Code() ==
                               ErrorCode::InvalidArgument);
    target.writeMask = 0x0F;
    target.format = Format::R32Float;
    NOVA_CHECK(context, ValidateRenderPipelineState(desc, limits, &diag).Code() ==
                               ErrorCode::UnsupportedPlatform);
    target.format = Format::RGBA8Unorm;
    target.blend.enabled = false;
    target.writeMask = 0x00;
    desc.depthStencil.format = Format::D32Float;
    desc.depthStencil.depthWriteEnabled = true;
    desc.depthStencil.depthCompare = CompareOp::Less;
    NOVA_CHECK(context, ValidateRenderPipelineState(desc, limits, &diag).IsOk());
    desc.depthStencil.format = Format::D24UnormS8Uint;
    desc.depthStencil.stencilEnabled = true;
    NOVA_CHECK(context, ValidateRenderPipelineState(desc, limits, &diag).IsOk());
    desc.depthStencil.format = Format::D32Float;
    NOVA_CHECK(context, ValidateRenderPipelineState(desc, limits, &diag).Code() ==
                               ErrorCode::InvalidArgument);
    desc.depthStencil.stencilEnabled = false;
    desc.depthStencil.depthWriteEnabled = false;
    desc.depthStencil.depthCompare = CompareOp::Always;
    desc.depthStencil.format = Format::Undefined;
    NOVA_CHECK(context, ValidateRenderPipelineState(desc, limits, &diag).IsOk());
    desc.depthStencil.depthWriteEnabled = true;
    NOVA_CHECK(context, ValidateRenderPipelineState(desc, limits, &diag).Code() ==
                               ErrorCode::InvalidArgument);
    desc.depthStencil.depthWriteEnabled = false;
    desc.depthStencil.depthCompare = CompareOp::Less;
    NOVA_CHECK(context, ValidateRenderPipelineState(desc, limits, &diag).Code() ==
                               ErrorCode::InvalidArgument);
    desc.depthStencil.depthCompare = CompareOp::Always;
    desc.depthStencil.format = Format::RGBA8Unorm;
    NOVA_CHECK(context, ValidateRenderPipelineState(desc, limits, &diag).Code() ==
                               ErrorCode::InvalidArgument);
    desc.depthStencil.format = Format::Undefined;
    desc.colorTargets = Span<const ColorTargetState>();
    NOVA_CHECK(context, ValidateRenderPipelineState(desc, limits, &diag).Code() ==
                               ErrorCode::InvalidArgument);
    desc.colorTargets = Span<const ColorTargetState>(&target, 1);
    ColorTargetState targets[5];
    for (u32 i = 0; i < 5; ++i) {
        targets[i].format = Format::RGBA8Unorm;
    }
    desc.colorTargets = Span<const ColorTargetState>(targets, 5);
    NOVA_CHECK(context, ValidateRenderPipelineState(desc, limits, &diag).Code() ==
                               ErrorCode::OutOfCapacity);
    desc.colorTargets = Span<const ColorTargetState>(&target, 1);
    desc.sampleCount = 3;
    NOVA_CHECK(context, ValidateRenderPipelineState(desc, limits, &diag).Code() ==
                               ErrorCode::UnsupportedPlatform);
    desc.sampleCount = 4;
    target.format = Format::R32Float;
    NOVA_CHECK(context, ValidateRenderPipelineState(desc, limits, &diag).Code() ==
                               ErrorCode::UnsupportedPlatform);
    target.format = Format::RGBA8Unorm;
    desc.sampleCount = 1;

    TestAllocator deviceAllocator;
    auto created = MakeDevice(deviceAllocator.Context());
    NOVA_CHECK(context, created.IsOk());
    if (created.IsErr()) {
        return;
    }
    Unique<NullDevice> device = std::move(created.Value());
    const Result<ShaderModuleHandle> vs = device->CreateShaderModule(ShaderDesc(ShaderStage::Vertex));
    const Result<ShaderModuleHandle> fs = device->CreateShaderModule(ShaderDesc(ShaderStage::Fragment));
    const Result<PipelineLayoutHandle> layout = CreateEmptyPipelineLayout(*device);
    NOVA_CHECK(context, vs.IsOk() && fs.IsOk() && layout.IsOk());
    if (vs.IsErr() || fs.IsErr() || layout.IsErr()) {
        return;
    }
    RenderPipelineDesc pipelineDesc;
    pipelineDesc.layout = layout.Value();
    pipelineDesc.vertexShader = vs.Value();
    pipelineDesc.fragmentShader = fs.Value();
    ColorTargetState color;
    color.format = Format::RGBA8Unorm;
    pipelineDesc.colorTargets = Span<const ColorTargetState>(&color, 1);
    NOVA_CHECK(context, device->CreateRenderPipeline(pipelineDesc).IsOk());
    RenderPipelineDesc bad = pipelineDesc;
    bad.depthStencil.depthWriteEnabled = true;
    NOVA_CHECK(context, device->CreateRenderPipeline(bad).Code() == ErrorCode::InvalidArgument);
    bad = pipelineDesc;
    bad.vertexShader = fs.Value();
    NOVA_CHECK(context, device->CreateRenderPipeline(bad).Code() == ErrorCode::InvalidArgument);
    bad = pipelineDesc;
    bad.fragmentShader = vs.Value();
    NOVA_CHECK(context, device->CreateRenderPipeline(bad).Code() == ErrorCode::InvalidArgument);
    bad = pipelineDesc;
    bad.depthStencil.format = Format::D32Float;
    bad.depthStencil.stencilEnabled = true;
    NOVA_CHECK(context, device->CreateRenderPipeline(bad).Code() == ErrorCode::InvalidArgument);
    bad = pipelineDesc;
    bad.depthStencil.format = Format::D32Float;
    bad.depthStencil.depthWriteEnabled = true;
    bad.depthStencil.depthCompare = CompareOp::Less;
    bad.colorTargets = Span<const ColorTargetState>(&color, 1);
    color.writeMask = 0x00;
    NOVA_CHECK(context, device->CreateRenderPipeline(bad).IsOk());
    color.writeMask = 0x0F;
    bad = pipelineDesc;
    color.format = Format::R32Float;
    NOVA_CHECK(context, device->CreateRenderPipeline(bad).Code() == ErrorCode::UnsupportedPlatform);
    color.format = Format::RGBA8Unorm;
}

void Bind05PipelineCache(TestContext& context) {
    TestAllocator allocatorA;
    TestAllocator allocatorB;
    {
        auto createdA = MakeDevice(allocatorA.Context());
        NOVA_CHECK(context, createdA.IsOk());
        if (createdA.IsErr()) {
            return;
        }
        Unique<NullDevice> deviceA = std::move(createdA.Value());
        const Result<ShaderModuleHandle> vsA = deviceA->CreateShaderModule(ShaderDesc(ShaderStage::Vertex));
        const Result<ShaderModuleHandle> fsA = deviceA->CreateShaderModule(ShaderDesc(ShaderStage::Fragment));
        const Result<PipelineLayoutHandle> layoutA = CreateEmptyPipelineLayout(*deviceA);
        NOVA_CHECK(context, vsA.IsOk() && fsA.IsOk() && layoutA.IsOk());
        if (vsA.IsErr() || fsA.IsErr() || layoutA.IsErr()) {
            return;
        }
        VertexBufferLayout buffer;
        buffer.slot = 0;
        buffer.stride = 16;
        VertexAttribute attribute;
        attribute.location = 0;
        attribute.bufferSlot = 0;
        attribute.format = VertexFormat::Float32x4;
        attribute.offset = 0;
        VertexLayoutDesc vertexLayout;
        vertexLayout.buffers = Span<const VertexBufferLayout>(&buffer, 1);
        vertexLayout.attributes = Span<const VertexAttribute>(&attribute, 1);
        ColorTargetState color;
        color.format = Format::RGBA8Unorm;
        RenderPipelineDesc desc;
        desc.layout = layoutA.Value();
        desc.vertexShader = vsA.Value();
        desc.fragmentShader = fsA.Value();
        desc.vertexLayout = vertexLayout;
        desc.colorTargets = Span<const ColorTargetState>(&color, 1);
        const PipelineKey128 keySpatial = PipelineCache::ComputeKey(desc);
        const PipelineKey128 keyAgain = PipelineCache::ComputeKey(desc);
        NOVA_CHECK(context, keySpatial.IsValid() && keySpatial == keyAgain);
        RenderPipelineDesc relabeled = desc;
        relabeled.label = StringView("different label");
        NOVA_CHECK(context, PipelineCache::ComputeKey(relabeled) == keySpatial);
        RenderPipelineDesc changedLayout = desc;
        VertexBufferLayout widerBuffer = buffer;
        widerBuffer.stride = 20;
        changedLayout.vertexLayout.buffers = Span<const VertexBufferLayout>(&widerBuffer, 1);
        NOVA_CHECK(context, PipelineCache::ComputeKey(changedLayout) != keySpatial);
        RenderPipelineDesc changedDepth = desc;
        changedDepth.depthStencil.format = Format::D32Float;
        changedDepth.depthStencil.depthWriteEnabled = true;
        changedDepth.depthStencil.depthCompare = CompareOp::Less;
        NOVA_CHECK(context, PipelineCache::ComputeKey(changedDepth) != keySpatial);
        RenderPipelineDesc changedColor = desc;
        ColorTargetState changedTarget;
        changedTarget.format = Format::RGBA8Unorm;
        changedTarget.blend.enabled = true;
        changedColor.colorTargets = Span<const ColorTargetState>(&changedTarget, 1);
        NOVA_CHECK(context, PipelineCache::ComputeKey(changedColor) != keySpatial);

        PipelineCache cache;
        NOVA_CHECK(context, cache.Initialize(allocatorA.Context(), *deviceA).IsOk());
        const Result<RenderPipelineHandle> first = cache.GetOrCreate(desc);
        NOVA_CHECK(context, first.IsOk() && first.Value().DeviceEpoch() == deviceA->GetEpoch());
        if (first.IsErr()) {
            return;
        }
        NOVA_CHECK(context, deviceA->Stats().pipelineCompilations == 1 && cache.Hits() == 0 &&
                                   cache.Misses() == 1 && cache.Size() == 1);
        RenderPipelineDesc secondDesc = desc;
        secondDesc.label = StringView("hit-label");
        const Result<RenderPipelineHandle> second = cache.GetOrCreate(secondDesc);
        NOVA_CHECK(context, second.IsOk() && second.Value() == first.Value());
        NOVA_CHECK(context, deviceA->Stats().pipelineCompilations == 1 && cache.Hits() == 1 &&
                                   cache.Misses() == 1 && cache.Size() == 1);
        const Result<RenderPipelineHandle> changedPipeline = cache.GetOrCreate(changedDepth);
        NOVA_CHECK(context, changedPipeline.IsOk() && changedPipeline.Value() != first.Value());
        NOVA_CHECK(context, deviceA->Stats().pipelineCompilations == 2 && cache.Misses() == 2 &&
                                   cache.Size() == 2);

        // Pipeline layout group-index validation.
        BindGroupLayoutDesc emptyLayoutDesc;
        emptyLayoutDesc.group = 0;
        const Result<BindGroupLayoutHandle> groupLayout0 = deviceA->CreateBindGroupLayout(emptyLayoutDesc);
        emptyLayoutDesc.group = 1;
        const Result<BindGroupLayoutHandle> groupLayout1 = deviceA->CreateBindGroupLayout(emptyLayoutDesc);
        NOVA_CHECK(context, groupLayout0.IsOk() && groupLayout1.IsOk());
        if (groupLayout0.IsOk() && groupLayout1.IsOk()) {
            const BindGroupLayoutHandle good[2] = {groupLayout0.Value(), groupLayout1.Value()};
            NOVA_CHECK(context, CreateEmptyPipelineLayoutFromArray(*deviceA, good, 2).IsOk());
            const BindGroupLayoutHandle wrongSlot[1] = {groupLayout1.Value()};
            NOVA_CHECK(context, CreateEmptyPipelineLayoutFromArray(*deviceA, wrongSlot, 1).Code() ==
                                       ErrorCode::InvalidArgument);
            const BindGroupLayoutHandle duplicateGroup[2] = {groupLayout0.Value(), groupLayout0.Value()};
            NOVA_CHECK(context, CreateEmptyPipelineLayoutFromArray(*deviceA, duplicateGroup, 2).Code() ==
                                       ErrorCode::InvalidArgument);
        }

        // Device rebuild invalidates old handles and cache entries.
        auto createdB = MakeDevice(allocatorB.Context());
        NOVA_CHECK(context, createdB.IsOk());
        if (createdB.IsErr()) {
            return;
        }
        Unique<NullDevice> deviceB = std::move(createdB.Value());
        NOVA_CHECK(context, deviceB->GetEpoch() != deviceA->GetEpoch());
        NOVA_CHECK(context, deviceB->GetRenderPipelineInfo(first.Value()).Code() ==
                                   ErrorCode::CrossContext);
        const Result<ShaderModuleHandle> vsB = deviceB->CreateShaderModule(ShaderDesc(ShaderStage::Vertex));
        const Result<ShaderModuleHandle> fsB = deviceB->CreateShaderModule(ShaderDesc(ShaderStage::Fragment));
        const Result<PipelineLayoutHandle> layoutB = CreateEmptyPipelineLayout(*deviceB);
        NOVA_CHECK(context, vsB.IsOk() && fsB.IsOk() && layoutB.IsOk());
        if (vsB.IsErr() || fsB.IsErr() || layoutB.IsErr()) {
            return;
        }
        RenderPipelineDesc descB = desc;
        descB.layout = layoutB.Value();
        descB.vertexShader = vsB.Value();
        descB.fragmentShader = fsB.Value();
        PipelineCache cacheB;
        NOVA_CHECK(context, cacheB.Initialize(allocatorB.Context(), *deviceB).IsOk());
        const Result<RenderPipelineHandle> rebuilt = cacheB.GetOrCreate(descB);
        NOVA_CHECK(context, rebuilt.IsOk() && rebuilt.Value() != first.Value() &&
                                   rebuilt.Value().DeviceEpoch() == deviceB->GetEpoch());
        NOVA_CHECK(context, deviceB->Stats().pipelineCompilations == 1 && cacheB.Misses() == 1);
        const Result<RenderPipelineHandle> rebuiltHit = cacheB.GetOrCreate(descB);
        NOVA_CHECK(context, rebuiltHit.IsOk() && rebuiltHit.Value() == rebuilt.Value() &&
                                   deviceB->Stats().pipelineCompilations == 1 && cacheB.Hits() == 1);
        NOVA_CHECK(context, deviceB->GetRenderPipelineInfo(first.Value()).Code() == ErrorCode::CrossContext);

        deviceA->SimulateDeviceLost(ErrorCode::DeviceLost);
        NOVA_CHECK(context, cache.GetOrCreate(desc).Code() == ErrorCode::DeviceLost);
        cache.Clear();
        NOVA_CHECK(context, cache.Size() == 0);
    }
    NOVA_CHECK(context, allocatorA.ActiveBlocks() == 0 && allocatorB.ActiveBlocks() == 0);
}

class ForwardingDevice final : public IDevice {
public:
    explicit ForwardingDevice(NullDevice* target) noexcept : m_target(target) {}

    void SetTarget(NullDevice* target) noexcept { m_target = target; }
    void SetEpochOverride(bool enabled, u32 epochValue) noexcept {
        m_overrideEpoch = enabled;
        m_epochValue = epochValue;
    }
    void SetShaderStageOverride(ShaderModuleHandle shader, ShaderStage stage) noexcept {
        m_overrideStageShader = shader;
        m_overrideStage = stage;
    }
    void ClearShaderStageOverride() noexcept { m_overrideStageShader = {}; }

    [[nodiscard]] BackendType GetBackendType() const noexcept override { return m_target->GetBackendType(); }
    [[nodiscard]] ShaderCacheIdentity GetShaderCacheIdentity() const noexcept override {
        return m_target->GetShaderCacheIdentity();
    }
    [[nodiscard]] DeviceTier GetTier() const noexcept override { return m_target->GetTier(); }
    [[nodiscard]] Feature GetFeatures() const noexcept override { return m_target->GetFeatures(); }
    [[nodiscard]] const Limits& GetLimits() const noexcept override { return m_target->GetLimits(); }
    [[nodiscard]] DeviceCaps GetCaps() const noexcept override { return m_target->GetCaps(); }
    [[nodiscard]] FormatCapabilities GetFormatCapabilities(Format format) const noexcept override {
        return m_target->GetFormatCapabilities(format);
    }
    [[nodiscard]] u32 GetEpoch() const noexcept override {
        return m_overrideEpoch ? m_epochValue : m_target->GetEpoch();
    }
    [[nodiscard]] bool IsLost() const noexcept override { return m_target->IsLost(); }
    [[nodiscard]] ErrorCode LostReason() const noexcept override { return m_target->LostReason(); }

    [[nodiscard]] Result<BufferHandle> CreateBuffer(const BufferDesc& desc) override {
        return m_target->CreateBuffer(desc);
    }
    [[nodiscard]] Result<TextureHandle> CreateTexture(const TextureDesc& desc) override {
        return m_target->CreateTexture(desc);
    }
    [[nodiscard]] Result<TextureViewHandle> CreateTextureView(TextureHandle texture,
                                                              const TextureViewDesc& desc) override {
        return m_target->CreateTextureView(texture, desc);
    }
    [[nodiscard]] Result<SamplerHandle> CreateSampler(const SamplerDesc& desc) override {
        return m_target->CreateSampler(desc);
    }
    [[nodiscard]] Result<ShaderModuleHandle> CreateShaderModule(const ShaderModuleDesc& desc) override {
        return m_target->CreateShaderModule(desc);
    }
    [[nodiscard]] Result<BindGroupLayoutHandle> CreateBindGroupLayout(const BindGroupLayoutDesc& desc) override {
        return m_target->CreateBindGroupLayout(desc);
    }
    [[nodiscard]] Result<BindGroupHandle> CreateBindGroup(const BindGroupDesc& desc) override {
        return m_target->CreateBindGroup(desc);
    }
    [[nodiscard]] Result<PipelineLayoutHandle> CreatePipelineLayout(const PipelineLayoutDesc& desc) override {
        return m_target->CreatePipelineLayout(desc);
    }
    [[nodiscard]] Result<RenderPipelineHandle> CreateRenderPipeline(const RenderPipelineDesc& desc) override {
        return m_target->CreateRenderPipeline(desc);
    }
    [[nodiscard]] Result<FenceHandle> CreateFence(u64 initialValue) override {
        return m_target->CreateFence(initialValue);
    }
    [[nodiscard]] Result<SwapchainHandle> CreateSwapchain(const SwapchainDesc& desc) override {
        return m_target->CreateSwapchain(desc);
    }

    [[nodiscard]] Result<void> DestroyResource(ResourceKind kind, u64 handleRaw) override {
        return m_target->DestroyResource(kind, handleRaw);
    }
    [[nodiscard]] Result<void> DestroyBuffer(BufferHandle handle) override { return m_target->DestroyBuffer(handle); }
    [[nodiscard]] Result<void> DestroyTexture(TextureHandle handle) override {
        return m_target->DestroyTexture(handle);
    }
    [[nodiscard]] Result<void> DestroyTextureView(TextureViewHandle handle) override {
        return m_target->DestroyTextureView(handle);
    }
    [[nodiscard]] Result<void> DestroySampler(SamplerHandle handle) override {
        return m_target->DestroySampler(handle);
    }
    [[nodiscard]] Result<void> DestroyShaderModule(ShaderModuleHandle handle) override {
        return m_target->DestroyShaderModule(handle);
    }
    [[nodiscard]] Result<void> DestroyBindGroupLayout(BindGroupLayoutHandle handle) override {
        return m_target->DestroyBindGroupLayout(handle);
    }
    [[nodiscard]] Result<void> DestroyBindGroup(BindGroupHandle handle) override {
        return m_target->DestroyBindGroup(handle);
    }
    [[nodiscard]] Result<void> DestroyPipelineLayout(PipelineLayoutHandle handle) override {
        return m_target->DestroyPipelineLayout(handle);
    }
    [[nodiscard]] Result<void> DestroyRenderPipeline(RenderPipelineHandle handle) override {
        return m_target->DestroyRenderPipeline(handle);
    }
    [[nodiscard]] Result<void> DestroyFence(FenceHandle handle) override { return m_target->DestroyFence(handle); }
    [[nodiscard]] Result<void> DestroySwapchain(SwapchainHandle handle) override {
        return m_target->DestroySwapchain(handle);
    }

    [[nodiscard]] Result<NormalizedBufferDesc> GetBufferDesc(BufferHandle handle) const override {
        return m_target->GetBufferDesc(handle);
    }
    [[nodiscard]] Result<NormalizedTextureDesc> GetTextureDesc(TextureHandle handle) const override {
        return m_target->GetTextureDesc(handle);
    }
    [[nodiscard]] Result<TextureHandle> GetTextureViewTexture(TextureViewHandle view) const override {
        return m_target->GetTextureViewTexture(view);
    }
    [[nodiscard]] Result<NormalizedTextureViewDesc> GetTextureViewDesc(TextureViewHandle view) const override {
        return m_target->GetTextureViewDesc(view);
    }
    [[nodiscard]] Result<ShaderStage> GetShaderStage(ShaderModuleHandle shader) const override {
        if (m_overrideStageShader.IsValid() && shader == m_overrideStageShader) {
            return Result<ShaderStage>::Success(m_overrideStage);
        }
        return m_target->GetShaderStage(shader);
    }
    [[nodiscard]] Result<const RenderPipelineInfo*> GetRenderPipelineInfo(
            RenderPipelineHandle pipeline) const override {
        return m_target->GetRenderPipelineInfo(pipeline);
    }
    [[nodiscard]] Result<BindGroupLayoutHandle> GetBindGroupLayoutHandle(BindGroupHandle group) const override {
        return m_target->GetBindGroupLayoutHandle(group);
    }
    [[nodiscard]] Result<u32> GetBindGroupGroup(BindGroupHandle group) const override {
        return m_target->GetBindGroupGroup(group);
    }
    [[nodiscard]] Result<const Array<NormalizedBindGroupEntry>*> GetBindGroupEntries(
            BindGroupHandle group) const override {
        return m_target->GetBindGroupEntries(group);
    }
    [[nodiscard]] Result<u32> GetPipelineLayoutGroupCount(PipelineLayoutHandle layout) const override {
        return m_target->GetPipelineLayoutGroupCount(layout);
    }
    [[nodiscard]] Result<BindGroupLayoutHandle> GetPipelineLayoutGroup(PipelineLayoutHandle layout,
                                                                       u32 groupIndex) const override {
        return m_target->GetPipelineLayoutGroup(layout, groupIndex);
    }
    [[nodiscard]] Result<u64> GetFenceValue(FenceHandle fence) const override {
        return m_target->GetFenceValue(fence);
    }

    [[nodiscard]] Result<void> WriteBuffer(BufferHandle buffer, u64 offset, Span<const u8> data) override {
        return m_target->WriteBuffer(buffer, offset, data);
    }
    [[nodiscard]] Result<SubmissionToken> Submit(const CommandBuffer& commandBuffer) override {
        return m_target->Submit(commandBuffer);
    }
    [[nodiscard]] bool IsComplete(SubmissionToken token) const noexcept override {
        return m_target->IsComplete(token);
    }
    [[nodiscard]] Result<void> WaitIdle() override { return m_target->WaitIdle(); }
    void Poll() noexcept override { m_target->Poll(); }
    void CollectGarbage() noexcept override { m_target->CollectGarbage(); }

    [[nodiscard]] Result<SwapchainImage> AcquireNextImage(SwapchainHandle swapchain) override {
        return m_target->AcquireNextImage(swapchain);
    }
    [[nodiscard]] Result<void> Present(SwapchainHandle swapchain, const SwapchainImage& image,
                                       SubmissionToken token) override {
        return m_target->Present(swapchain, image, token);
    }
    [[nodiscard]] Result<void> ReconfigureSwapchain(SwapchainHandle swapchain, u32 width, u32 height) override {
        return m_target->ReconfigureSwapchain(swapchain, width, height);
    }

    [[nodiscard]] UploadRing& GetUploadRing() noexcept override { return m_target->GetUploadRing(); }
    [[nodiscard]] const UploadRing& GetUploadRing() const noexcept override { return m_target->GetUploadRing(); }

    [[nodiscard]] Result<void> RetireTexture(TextureHandle texture, TextureViewHandle ownedView) override {
        return m_target->RetireTexture(texture, ownedView);
    }
    [[nodiscard]] TextureRetirementStats TextureRetirements() const noexcept override {
        return m_target->TextureRetirements();
    }
    [[nodiscard]] Result<void> RetireOffscreenTexture(TextureHandle texture, TextureViewHandle ownedView) override {
        return m_target->RetireOffscreenTexture(texture, ownedView);
    }

private:
    NullDevice* m_target = nullptr;
    bool m_overrideEpoch = false;
    u32 m_epochValue = 0;
    ShaderModuleHandle m_overrideStageShader{};
    ShaderStage m_overrideStage = ShaderStage::None;
};

[[nodiscard]] RenderPipelineDesc MakeSimplePipelineDesc(PipelineLayoutHandle layout, ShaderModuleHandle vs,
                                                        ShaderModuleHandle fs, const VertexBufferLayout* vb,
                                                        const VertexAttribute* va,
                                                        const ColorTargetState* color) noexcept {
    RenderPipelineDesc desc;
    desc.layout = layout;
    desc.vertexShader = vs;
    desc.fragmentShader = fs;
    desc.vertexLayout.buffers = Span<const VertexBufferLayout>(vb, 1);
    desc.vertexLayout.attributes = Span<const VertexAttribute>(va, 1);
    desc.colorTargets = Span<const ColorTargetState>(color, 1);
    return desc;
}

void Bind06PipelineLayoutSwapAndMismatch(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        const Result<ShaderModuleHandle> vs = device->CreateShaderModule(ShaderDesc(ShaderStage::Vertex));
        const Result<ShaderModuleHandle> fs = device->CreateShaderModule(ShaderDesc(ShaderStage::Fragment));
        NOVA_CHECK(context, vs.IsOk() && fs.IsOk());
        if (vs.IsErr() || fs.IsErr()) {
            return;
        }

        // Distinct pipeline layouts (empty vs empty, UBO vs texture, 1-group vs 2-group).
        const Result<PipelineLayoutHandle> layoutEmptyA = CreateEmptyPipelineLayout(*device);
        const Result<PipelineLayoutHandle> layoutEmptyB = CreateEmptyPipelineLayout(*device);

        BindingLayoutEntry uboEntry;
        uboEntry.binding = 0;
        uboEntry.type = BindingType::UniformBuffer;
        uboEntry.visibility = ShaderStage::Vertex | ShaderStage::Fragment;
        BindGroupLayoutDesc bgl0UboDesc;
        bgl0UboDesc.group = 0;
        bgl0UboDesc.entries = Span<const BindingLayoutEntry>(&uboEntry, 1);
        const Result<BindGroupLayoutHandle> bgl0Ubo = device->CreateBindGroupLayout(bgl0UboDesc);

        BindingLayoutEntry texEntry;
        texEntry.binding = 0;
        texEntry.type = BindingType::SampledTexture;
        texEntry.visibility = ShaderStage::Fragment;
        BindGroupLayoutDesc bgl0TexDesc;
        bgl0TexDesc.group = 0;
        bgl0TexDesc.entries = Span<const BindingLayoutEntry>(&texEntry, 1);
        const Result<BindGroupLayoutHandle> bgl0Tex = device->CreateBindGroupLayout(bgl0TexDesc);

        BindingLayoutEntry group1Entry;
        group1Entry.binding = 0;
        group1Entry.type = BindingType::Sampler;
        group1Entry.visibility = ShaderStage::Fragment;
        BindGroupLayoutDesc bgl1Desc;
        bgl1Desc.group = 1;
        bgl1Desc.entries = Span<const BindingLayoutEntry>(&group1Entry, 1);
        const Result<BindGroupLayoutHandle> bgl1 = device->CreateBindGroupLayout(bgl1Desc);

        NOVA_CHECK(context, layoutEmptyA.IsOk() && layoutEmptyB.IsOk() && bgl0Ubo.IsOk() && bgl0Tex.IsOk() &&
                                   bgl1.IsOk());
        if (layoutEmptyA.IsErr() || layoutEmptyB.IsErr() || bgl0Ubo.IsErr() || bgl0Tex.IsErr() || bgl1.IsErr()) {
            return;
        }
        const BindGroupLayoutHandle bglUboArr[1] = {bgl0Ubo.Value()};
        const BindGroupLayoutHandle bglTexArr[1] = {bgl0Tex.Value()};
        const BindGroupLayoutHandle bglTwoArr[2] = {bgl0Ubo.Value(), bgl1.Value()};
        const Result<PipelineLayoutHandle> layoutUbo = CreateEmptyPipelineLayoutFromArray(*device, bglUboArr, 1);
        const Result<PipelineLayoutHandle> layoutTex = CreateEmptyPipelineLayoutFromArray(*device, bglTexArr, 1);
        const Result<PipelineLayoutHandle> layoutTwo = CreateEmptyPipelineLayoutFromArray(*device, bglTwoArr, 2);
        NOVA_CHECK(context, layoutUbo.IsOk() && layoutTex.IsOk() && layoutTwo.IsOk());
        if (layoutUbo.IsErr() || layoutTex.IsErr() || layoutTwo.IsErr()) {
            return;
        }

        VertexBufferLayout vb;
        vb.slot = 0;
        vb.stride = 16;
        VertexAttribute va;
        va.location = 0;
        va.bufferSlot = 0;
        va.format = VertexFormat::Float32x4;
        va.offset = 0;
        ColorTargetState color;
        color.format = Format::RGBA8Unorm;

        // 1. Standalone PipelineLayoutHandle-swap invalidation with identical VS/FS/vertex/state.
        RenderPipelineDesc descEmptyA =
                MakeSimplePipelineDesc(layoutEmptyA.Value(), vs.Value(), fs.Value(), &vb, &va, &color);
        RenderPipelineDesc descEmptyB = descEmptyA;
        descEmptyB.layout = layoutEmptyB.Value();
        RenderPipelineDesc descUbo = descEmptyA;
        descUbo.layout = layoutUbo.Value();
        RenderPipelineDesc descTex = descEmptyA;
        descTex.layout = layoutTex.Value();
        RenderPipelineDesc descTwo = descEmptyA;
        descTwo.layout = layoutTwo.Value();

        const PipelineKey128 keyEmptyA = PipelineCache::ComputeKey(descEmptyA);
        const PipelineKey128 keyEmptyB = PipelineCache::ComputeKey(descEmptyB);
        const PipelineKey128 keyUbo = PipelineCache::ComputeKey(descUbo);
        const PipelineKey128 keyTex = PipelineCache::ComputeKey(descTex);
        const PipelineKey128 keyTwo = PipelineCache::ComputeKey(descTwo);
        NOVA_CHECK(context, keyEmptyA != keyEmptyB && keyEmptyA != keyUbo && keyUbo != keyTex && keyUbo != keyTwo);

        PipelineCache cache;
        NOVA_CHECK(context, cache.Initialize(allocator.Context(), *device).IsOk());
        const Result<RenderPipelineHandle> psoEmptyA = cache.GetOrCreate(descEmptyA);
        const Result<RenderPipelineHandle> psoEmptyB = cache.GetOrCreate(descEmptyB);
        const Result<RenderPipelineHandle> psoUbo = cache.GetOrCreate(descUbo);
        const Result<RenderPipelineHandle> psoTex = cache.GetOrCreate(descTex);
        const Result<RenderPipelineHandle> psoTwo = cache.GetOrCreate(descTwo);
        NOVA_CHECK(context, psoEmptyA.IsOk() && psoEmptyB.IsOk() && psoUbo.IsOk() && psoTex.IsOk() && psoTwo.IsOk());
        if (psoEmptyA.IsErr() || psoEmptyB.IsErr() || psoUbo.IsErr() || psoTex.IsErr() || psoTwo.IsErr()) {
            return;
        }
        NOVA_CHECK(context, psoEmptyA.Value() != psoEmptyB.Value() && psoEmptyA.Value() != psoUbo.Value() &&
                                   psoUbo.Value() != psoTex.Value() && psoUbo.Value() != psoTwo.Value() &&
                                   psoTex.Value() != psoTwo.Value());
        NOVA_CHECK(context, cache.Size() == 5 && cache.Misses() == 5 && cache.Hits() == 0 &&
                                   device->Stats().pipelineCompilations == 5);
        // Repeat lookups hit their exact corresponding handles.
        NOVA_CHECK(context, cache.GetOrCreate(descEmptyA).Value() == psoEmptyA.Value());
        NOVA_CHECK(context, cache.GetOrCreate(descEmptyB).Value() == psoEmptyB.Value());
        NOVA_CHECK(context, cache.GetOrCreate(descUbo).Value() == psoUbo.Value());
        NOVA_CHECK(context, cache.GetOrCreate(descTex).Value() == psoTex.Value());
        NOVA_CHECK(context, cache.GetOrCreate(descTwo).Value() == psoTwo.Value());
        NOVA_CHECK(context, cache.Hits() == 5 && cache.Misses() == 5 && device->Stats().pipelineCompilations == 5);
        const Result<const RenderPipelineInfo*> infoUbo = device->GetRenderPipelineInfo(psoUbo.Value());
        const Result<const RenderPipelineInfo*> infoTex = device->GetRenderPipelineInfo(psoTex.Value());
        NOVA_CHECK(context, infoUbo.IsOk() && infoUbo.Value()->layout == layoutUbo.Value() &&
                                   infoTex.IsOk() && infoTex.Value()->layout == layoutTex.Value());

        // 2. Destroy pipeline + PipelineLayoutHandle + recreate at same slot (generation bump).
        NOVA_CHECK(context, device->DestroyRenderPipeline(psoEmptyA.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyPipelineLayout(layoutEmptyA.Value()).IsOk());
        const Result<PipelineLayoutHandle> layoutRecreated = CreateEmptyPipelineLayout(*device);
        NOVA_CHECK(context, layoutRecreated.IsOk());
        if (layoutRecreated.IsErr()) {
            return;
        }
        NOVA_CHECK(context, layoutRecreated.Value() != layoutEmptyA.Value());
        NOVA_CHECK(context, layoutRecreated.Value().Index() == layoutEmptyA.Value().Index() &&
                                   layoutRecreated.Value().Generation() > layoutEmptyA.Value().Generation());
        // Querying with retired layout handle evicts stale PSO and fails with InvalidHandle.
        const Result<RenderPipelineHandle> staleLookup = cache.GetOrCreate(descEmptyA);
        NOVA_CHECK(context, staleLookup.IsErr() && staleLookup.Code() == ErrorCode::InvalidHandle);
        NOVA_CHECK(context, cache.StaleEvictions() == 1 && cache.Size() == 4);
        // Querying with recreated layout handle creates a distinct fresh PSO.
        RenderPipelineDesc descRecreated = descEmptyA;
        descRecreated.layout = layoutRecreated.Value();
        const Result<RenderPipelineHandle> psoRecreated = cache.GetOrCreate(descRecreated);
        NOVA_CHECK(context, psoRecreated.IsOk() && psoRecreated.Value() != psoEmptyA.Value());
        if (psoRecreated.IsOk()) {
            const Result<const RenderPipelineInfo*> infoRecreated = device->GetRenderPipelineInfo(psoRecreated.Value());
            NOVA_CHECK(context, infoRecreated.IsOk() && infoRecreated.Value()->layout == layoutRecreated.Value());
        }

        // 3. PipelineProgramDesc bind-group layout mismatch and structSize validation.
        BindingLayoutEntry progBglEntries[3];
        progBglEntries[0].binding = 0;
        progBglEntries[0].type = BindingType::UniformBuffer;
        progBglEntries[0].visibility = ShaderStage::Vertex | ShaderStage::Fragment;
        progBglEntries[1].binding = 1;
        progBglEntries[1].type = BindingType::SampledTexture;
        progBglEntries[1].visibility = ShaderStage::Fragment;
        progBglEntries[2].binding = 2;
        progBglEntries[2].type = BindingType::Sampler;
        progBglEntries[2].visibility = ShaderStage::Fragment;
        BindGroupLayoutDesc progBglDesc;
        progBglDesc.group = 0;
        progBglDesc.entries = Span<const BindingLayoutEntry>(progBglEntries, 3);
        const Result<BindGroupLayoutHandle> progBglGood = device->CreateBindGroupLayout(progBglDesc);

        BindingLayoutEntry progBglWrongVis[3] = {progBglEntries[0], progBglEntries[1], progBglEntries[2]};
        progBglWrongVis[0].visibility = ShaderStage::Vertex;
        BindGroupLayoutDesc progBglWrongVisDesc;
        progBglWrongVisDesc.group = 0;
        progBglWrongVisDesc.entries = Span<const BindingLayoutEntry>(progBglWrongVis, 3);
        const Result<BindGroupLayoutHandle> progBglBadVis = device->CreateBindGroupLayout(progBglWrongVisDesc);
        NOVA_CHECK(context, progBglGood.IsOk() && progBglBadVis.IsOk());
        if (progBglGood.IsErr() || progBglBadVis.IsErr()) {
            return;
        }
        const BindGroupLayoutHandle goodArr[1] = {progBglGood.Value()};
        const BindGroupLayoutHandle badVisArr[1] = {progBglBadVis.Value()};
        const Result<PipelineLayoutHandle> progLayoutGood = CreateEmptyPipelineLayoutFromArray(*device, goodArr, 1);
        const Result<PipelineLayoutHandle> progLayoutBadVis = CreateEmptyPipelineLayoutFromArray(*device, badVisArr, 1);
        NOVA_CHECK(context, progLayoutGood.IsOk() && progLayoutBadVis.IsOk());
        if (progLayoutGood.IsErr() || progLayoutBadVis.IsErr()) {
            return;
        }

        PipelineShaderInputDesc progInput;
        progInput.location = 0;
        progInput.scalar = ShaderScalarType::Float32;
        progInput.components = 4;
        PipelineUniformBlockMapping progUbo;
        progUbo.group = 0;
        progUbo.binding = 0;
        progUbo.bindingPoint = 0;
        progUbo.visibility = ShaderStage::Vertex | ShaderStage::Fragment;
        progUbo.byteSize = 64;
        progUbo.aliases[0] = PipelineStageAlias{ShaderStage::Vertex, StringView("uFrame"), false};
        progUbo.aliasCount = 1;
        PipelineCombinedSamplerMapping progSamp;
        progSamp.imageGroup = 0;
        progSamp.imageBinding = 1;
        progSamp.samplerGroup = 0;
        progSamp.samplerBinding = 2;
        progSamp.textureUnit = 0;
        progSamp.visibility = ShaderStage::Fragment;
        progSamp.aliases[0] = PipelineStageAlias{ShaderStage::Fragment, StringView("uTex"), false};
        progSamp.aliasCount = 1;
        PipelineProgramDesc progDesc;
        progDesc.inputs = Span<const PipelineShaderInputDesc>(&progInput, 1);
        progDesc.uniformBlocks = Span<const PipelineUniformBlockMapping>(&progUbo, 1);
        progDesc.combinedSamplers = Span<const PipelineCombinedSamplerMapping>(&progSamp, 1);

        RenderPipelineDesc descProgGood =
                MakeSimplePipelineDesc(progLayoutGood.Value(), vs.Value(), fs.Value(), &vb, &va, &color);
        descProgGood.programDesc = &progDesc;
        const Result<RenderPipelineHandle> psoProgGood = cache.GetOrCreate(descProgGood);
        NOVA_CHECK(context, psoProgGood.IsOk());
        if (psoProgGood.IsOk()) {
            NOVA_CHECK(context, cache.GetOrCreate(descProgGood).Value() == psoProgGood.Value());
            const size_t sizeBeforeMismatch = cache.Size();
            // Swap layout to mismatched binding types (layoutTex) and visibility (progLayoutBadVis).
            RenderPipelineDesc descProgWrongType = descProgGood;
            descProgWrongType.layout = layoutTex.Value();
            NOVA_CHECK(context, cache.GetOrCreate(descProgWrongType).Code() == ErrorCode::InvalidArgument);
            RenderPipelineDesc descProgWrongVis = descProgGood;
            descProgWrongVis.layout = progLayoutBadVis.Value();
            NOVA_CHECK(context, cache.GetOrCreate(descProgWrongVis).Code() == ErrorCode::InvalidArgument);
            // Corrupted structSize must NOT false-hit the cached valid programDesc pipeline.
            PipelineProgramDesc badStructSizeProg = progDesc;
            badStructSizeProg.structSize = 0u;
            RenderPipelineDesc descBadStructSize = descProgGood;
            descBadStructSize.programDesc = &badStructSizeProg;
            NOVA_CHECK(context, cache.GetOrCreate(descBadStructSize).Code() == ErrorCode::InvalidArgument);
            NOVA_CHECK(context, cache.Size() == sizeBeforeMismatch);
            NOVA_CHECK(context, cache.GetOrCreate(descProgGood).Value() == psoProgGood.Value());
        }

        // 4. Shader-stage mismatch rejection (direct + forced collision + corrupted live stage query).
        const PipelineKey128 stageCollisionKey{UINT64_C(0x57A6E00000000001), UINT64_C(0x57A6E00000000002)};
        const Result<RenderPipelineHandle> stageValid = cache.GetOrCreateWithForcedKeyForTest(descUbo, stageCollisionKey);
        NOVA_CHECK(context, stageValid.IsOk());
        RenderPipelineDesc swappedVs = descUbo;
        swappedVs.vertexShader = fs.Value();
        NOVA_CHECK(context, cache.GetOrCreate(swappedVs).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, cache.GetOrCreateWithForcedKeyForTest(swappedVs, stageCollisionKey).Code() ==
                                   ErrorCode::InvalidArgument);
        RenderPipelineDesc swappedFs = descUbo;
        swappedFs.fragmentShader = vs.Value();
        NOVA_CHECK(context, cache.GetOrCreate(swappedFs).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, cache.GetOrCreateWithForcedKeyForTest(swappedFs, stageCollisionKey).Code() ==
                                   ErrorCode::InvalidArgument);

        ForwardingDevice stageProxy(device.Get());
        PipelineCache stageProxyCache;
        NOVA_CHECK(context, stageProxyCache.Initialize(allocator.Context(), stageProxy).IsOk());
        const Result<RenderPipelineHandle> proxyPso = stageProxyCache.GetOrCreate(descUbo);
        NOVA_CHECK(context, proxyPso.IsOk() && stageProxyCache.Size() == 1);
        // Simulate corrupted shader stage on cached VS -> cache must evict stale entry, not hit.
        stageProxy.SetShaderStageOverride(vs.Value(), ShaderStage::Fragment);
        const Result<RenderPipelineHandle> proxyRebuilt = stageProxyCache.GetOrCreate(descUbo);
        NOVA_CHECK(context, proxyRebuilt.IsOk() && proxyRebuilt.Value() != proxyPso.Value());
        NOVA_CHECK(context, stageProxyCache.StaleEvictions() == 1 && stageProxyCache.Misses() == 2 &&
                                   stageProxyCache.Hits() == 0);
        stageProxy.SetShaderStageOverride(fs.Value(), ShaderStage::Vertex);
        const Result<RenderPipelineHandle> proxyRebuiltFs = stageProxyCache.GetOrCreate(descUbo);
        NOVA_CHECK(context, proxyRebuiltFs.IsOk() && proxyRebuiltFs.Value() != proxyRebuilt.Value());
        NOVA_CHECK(context, stageProxyCache.StaleEvictions() == 2 && stageProxyCache.Misses() == 3 &&
                                   stageProxyCache.Hits() == 0);
        stageProxy.ClearShaderStageOverride();
        stageProxyCache.DestroyAllPipelines();

        // 5. Direct RenderPipelineDescMatchesInfo & CopyPipelineProgramDesc boundary checks.
        if (psoProgGood.IsOk()) {
            const Result<const RenderPipelineInfo*> progInfo = device->GetRenderPipelineInfo(psoProgGood.Value());
            NOVA_CHECK(context, progInfo.IsOk() && progInfo.Value() != nullptr);
            if (progInfo.IsOk() && progInfo.Value() != nullptr) {
                NOVA_CHECK(context, RenderPipelineDescMatchesInfo(descProgGood, *progInfo.Value()));
                RenderPipelineDesc swappedLayoutDesc = descProgGood;
                swappedLayoutDesc.layout = layoutUbo.Value();
                NOVA_CHECK(context, !RenderPipelineDescMatchesInfo(swappedLayoutDesc, *progInfo.Value()));
                RenderPipelineDesc invalidLayoutDesc = descProgGood;
                invalidLayoutDesc.layout = PipelineLayoutHandle{};
                NOVA_CHECK(context, !RenderPipelineDescMatchesInfo(invalidLayoutDesc, *progInfo.Value()));
                PipelineProgramDesc badStructProg = progDesc;
                badStructProg.structSize = static_cast<u32>(sizeof(PipelineProgramDesc) - 4u);
                RenderPipelineDesc badStructDesc = descProgGood;
                badStructDesc.programDesc = &badStructProg;
                NOVA_CHECK(context, !RenderPipelineDescMatchesInfo(badStructDesc, *progInfo.Value()));
                const Limits limits;
                NOVA_CHECK(context, ValidatePipelineProgramDesc(badStructProg, descProgGood, limits).Code() ==
                                           ErrorCode::InvalidArgument);
            }
        }
        OwnedPipelineProgramDesc ownedCopy;
        NOVA_CHECK(context, CopyPipelineProgramDesc(progDesc, AllocatorContext{}, ownedCopy).Code() ==
                                   ErrorCode::InvalidArgument);
        TestAllocator copyOomAlloc;
        copyOomAlloc.FailAll();
        NOVA_CHECK(context, CopyPipelineProgramDesc(progDesc, copyOomAlloc.Context(), ownedCopy).Code() ==
                                   ErrorCode::OutOfMemory);
        NOVA_CHECK(context, copyOomAlloc.ActiveBlocks() == 0);

        cache.DestroyAllPipelines();
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Bind07PipelineCacheForcedCollisions(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        const Result<ShaderModuleHandle> vs = device->CreateShaderModule(ShaderDesc(ShaderStage::Vertex));
        const Result<ShaderModuleHandle> fs = device->CreateShaderModule(ShaderDesc(ShaderStage::Fragment));
        const Result<PipelineLayoutHandle> layoutA = CreateEmptyPipelineLayout(*device);
        const Result<PipelineLayoutHandle> layoutB = CreateEmptyPipelineLayout(*device);
        NOVA_CHECK(context, vs.IsOk() && fs.IsOk() && layoutA.IsOk() && layoutB.IsOk());
        if (vs.IsErr() || fs.IsErr() || layoutA.IsErr() || layoutB.IsErr()) {
            return;
        }

        PipelineCache cache;
        NOVA_CHECK(context, cache.Initialize(allocator.Context(), *device).IsOk());
        const PipelineKey128 forcedKey{UINT64_C(0xC0111DE000000011), UINT64_C(0xC0111DE000000022)};

        VertexBufferLayout vb16;
        vb16.slot = 0;
        vb16.stride = 16;
        VertexAttribute va0;
        va0.location = 0;
        va0.bufferSlot = 0;
        va0.format = VertexFormat::Float32x4;
        va0.offset = 0;
        ColorTargetState colorOpaque;
        colorOpaque.format = Format::RGBA8Unorm;

        // 1. Forced 128-bit collision on PipelineLayoutHandle swap.
        RenderPipelineDesc descLayoutA =
                MakeSimplePipelineDesc(layoutA.Value(), vs.Value(), fs.Value(), &vb16, &va0, &colorOpaque);
        RenderPipelineDesc descLayoutB = descLayoutA;
        descLayoutB.layout = layoutB.Value();

        const Result<RenderPipelineHandle> psoLayoutA = cache.GetOrCreateWithForcedKeyForTest(descLayoutA, forcedKey);
        const Result<RenderPipelineHandle> psoLayoutB = cache.GetOrCreateWithForcedKeyForTest(descLayoutB, forcedKey);
        NOVA_CHECK(context, psoLayoutA.IsOk() && psoLayoutB.IsOk() && psoLayoutA.Value() != psoLayoutB.Value());
        NOVA_CHECK(context, cache.HashCollisions() == 1 && cache.Size() == 2 && cache.Misses() == 2);
        NOVA_CHECK(context, cache.GetOrCreateWithForcedKeyForTest(descLayoutA, forcedKey).Value() == psoLayoutA.Value());
        NOVA_CHECK(context, cache.GetOrCreateWithForcedKeyForTest(descLayoutB, forcedKey).Value() == psoLayoutB.Value());
        NOVA_CHECK(context, cache.Hits() == 2);

        // 2. Forced 128-bit collision on BlendState and writeMask variations.
        ColorTargetState colorAlpha = colorOpaque;
        colorAlpha.blend.enabled = true;
        colorAlpha.blend.color = BlendComponent{BlendFactor::SrcAlpha, BlendFactor::OneMinusSrcAlpha, BlendOp::Add};
        colorAlpha.blend.alpha = BlendComponent{BlendFactor::One, BlendFactor::OneMinusSrcAlpha, BlendOp::Add};
        ColorTargetState colorAdditive = colorAlpha;
        colorAdditive.blend.color.dstFactor = BlendFactor::One;
        ColorTargetState colorMask = colorOpaque;
        colorMask.writeMask = 0x07;

        RenderPipelineDesc descAlpha = descLayoutA;
        descAlpha.colorTargets = Span<const ColorTargetState>(&colorAlpha, 1);
        RenderPipelineDesc descAdditive = descLayoutA;
        descAdditive.colorTargets = Span<const ColorTargetState>(&colorAdditive, 1);
        RenderPipelineDesc descMask = descLayoutA;
        descMask.colorTargets = Span<const ColorTargetState>(&colorMask, 1);

        const Result<RenderPipelineHandle> psoAlpha = cache.GetOrCreateWithForcedKeyForTest(descAlpha, forcedKey);
        const Result<RenderPipelineHandle> psoAdditive = cache.GetOrCreateWithForcedKeyForTest(descAdditive, forcedKey);
        const Result<RenderPipelineHandle> psoMask = cache.GetOrCreateWithForcedKeyForTest(descMask, forcedKey);
        NOVA_CHECK(context, psoAlpha.IsOk() && psoAdditive.IsOk() && psoMask.IsOk());
        NOVA_CHECK(context, psoAlpha.Value() != psoLayoutA.Value() && psoAdditive.Value() != psoAlpha.Value() &&
                                   psoMask.Value() != psoLayoutA.Value() && psoMask.Value() != psoAlpha.Value());
        NOVA_CHECK(context, cache.GetOrCreateWithForcedKeyForTest(descAlpha, forcedKey).Value() == psoAlpha.Value());
        NOVA_CHECK(context,
                   cache.GetOrCreateWithForcedKeyForTest(descAdditive, forcedKey).Value() == psoAdditive.Value());
        NOVA_CHECK(context, cache.GetOrCreateWithForcedKeyForTest(descMask, forcedKey).Value() == psoMask.Value());

        // 3. Forced 128-bit collision on VertexLayout (distinct layouts miss; reordered identical layout hits!).
        VertexBufferLayout vb20 = vb16;
        vb20.stride = 20;
        RenderPipelineDesc descStride20 = descLayoutA;
        descStride20.vertexLayout.buffers = Span<const VertexBufferLayout>(&vb20, 1);

        VertexBufferLayout vbInst = vb16;
        vbInst.perInstance = true;
        RenderPipelineDesc descInst = descLayoutA;
        descInst.vertexLayout.buffers = Span<const VertexBufferLayout>(&vbInst, 1);

        VertexBufferLayout twoBufsA[2];
        twoBufsA[0] = VertexBufferLayout{0, 16, false};
        twoBufsA[1] = VertexBufferLayout{1, 12, true};
        VertexAttribute twoAttrsA[2];
        twoAttrsA[0] = VertexAttribute{0, 0, VertexFormat::Float32x4, 0};
        twoAttrsA[1] = VertexAttribute{1, 1, VertexFormat::Float32x3, 0};
        RenderPipelineDesc descTwoVertsA = descLayoutA;
        descTwoVertsA.vertexLayout.buffers = Span<const VertexBufferLayout>(twoBufsA, 2);
        descTwoVertsA.vertexLayout.attributes = Span<const VertexAttribute>(twoAttrsA, 2);

        VertexBufferLayout twoBufsRev[2] = {twoBufsA[1], twoBufsA[0]};
        VertexAttribute twoAttrsRev[2] = {twoAttrsA[1], twoAttrsA[0]};
        RenderPipelineDesc descTwoVertsRev = descLayoutA;
        descTwoVertsRev.vertexLayout.buffers = Span<const VertexBufferLayout>(twoBufsRev, 2);
        descTwoVertsRev.vertexLayout.attributes = Span<const VertexAttribute>(twoAttrsRev, 2);

        const Result<RenderPipelineHandle> psoStride20 = cache.GetOrCreateWithForcedKeyForTest(descStride20, forcedKey);
        const Result<RenderPipelineHandle> psoInst = cache.GetOrCreateWithForcedKeyForTest(descInst, forcedKey);
        const Result<RenderPipelineHandle> psoTwoVerts =
                cache.GetOrCreateWithForcedKeyForTest(descTwoVertsA, forcedKey);
        const u64 hitsBeforePermuted = cache.Hits();
        const u64 missesBeforePermuted = cache.Misses();
        const Result<RenderPipelineHandle> psoTwoVertsHit =
                cache.GetOrCreateWithForcedKeyForTest(descTwoVertsRev, forcedKey);
        NOVA_CHECK(context, psoStride20.IsOk() && psoInst.IsOk() && psoTwoVerts.IsOk() && psoTwoVertsHit.IsOk());
        NOVA_CHECK(context, psoStride20.Value() != psoLayoutA.Value() && psoInst.Value() != psoStride20.Value() &&
                                   psoTwoVerts.Value() != psoLayoutA.Value());
        // Canonical order-independent vertex layout match must HIT the exact same PSO handle.
        NOVA_CHECK(context, psoTwoVertsHit.Value() == psoTwoVerts.Value() &&
                                   cache.Hits() == hitsBeforePermuted + 1 &&
                                   cache.Misses() == missesBeforePermuted);

        // 4. Forced 128-bit collision on DepthStencil, StencilReference, and PrimitiveState.
        RenderPipelineDesc descDepth = descLayoutA;
        descDepth.depthStencil.format = Format::D32Float;
        descDepth.depthStencil.depthWriteEnabled = true;
        descDepth.depthStencil.depthCompare = CompareOp::Less;

        RenderPipelineDesc descStencil1 = descLayoutA;
        descStencil1.depthStencil.format = Format::D24UnormS8Uint;
        descStencil1.depthStencil.stencilEnabled = true;
        descStencil1.depthStencil.stencilReference = 1u;

        RenderPipelineDesc descStencil2 = descStencil1;
        descStencil2.depthStencil.stencilReference = 2u;

        RenderPipelineDesc descCullFront = descLayoutA;
        descCullFront.primitive.cullMode = CullMode::Front;

        const Result<RenderPipelineHandle> psoDepth = cache.GetOrCreateWithForcedKeyForTest(descDepth, forcedKey);
        const Result<RenderPipelineHandle> psoStencil1 = cache.GetOrCreateWithForcedKeyForTest(descStencil1, forcedKey);
        const Result<RenderPipelineHandle> psoStencil2 = cache.GetOrCreateWithForcedKeyForTest(descStencil2, forcedKey);
        const Result<RenderPipelineHandle> psoCullFront =
                cache.GetOrCreateWithForcedKeyForTest(descCullFront, forcedKey);
        NOVA_CHECK(context, psoDepth.IsOk() && psoStencil1.IsOk() && psoStencil2.IsOk() && psoCullFront.IsOk());
        NOVA_CHECK(context, psoDepth.Value() != psoLayoutA.Value() && psoStencil1.Value() != psoDepth.Value() &&
                                   psoStencil2.Value() != psoStencil1.Value() &&
                                   psoCullFront.Value() != psoLayoutA.Value());

        // 5. Forced 128-bit collision on PipelineProgramDesc presence, orientation, and mappingDigest.
        PipelineShaderInputDesc progInput{0, ShaderScalarType::Float32, 4};
        PipelineProgramDesc progDirect;
        progDirect.outputOrientation = PipelineOutputOrientation::Direct;
        progDirect.inputs = Span<const PipelineShaderInputDesc>(&progInput, 1);
        progDirect.mappingDigest.bytes[0] = 0xAAu;

        PipelineProgramDesc progOffscreen = progDirect;
        progOffscreen.outputOrientation = PipelineOutputOrientation::OffscreenFbo;

        PipelineProgramDesc progOtherDigest = progDirect;
        progOtherDigest.mappingDigest.bytes[0] = 0xBBu;

        RenderPipelineDesc descProgDirect = descLayoutA;
        descProgDirect.programDesc = &progDirect;
        RenderPipelineDesc descProgOffscreen = descLayoutA;
        descProgOffscreen.programDesc = &progOffscreen;
        RenderPipelineDesc descProgOtherDigest = descLayoutA;
        descProgOtherDigest.programDesc = &progOtherDigest;

        const Result<RenderPipelineHandle> psoProgDirect =
                cache.GetOrCreateWithForcedKeyForTest(descProgDirect, forcedKey);
        const Result<RenderPipelineHandle> psoProgOffscreen =
                cache.GetOrCreateWithForcedKeyForTest(descProgOffscreen, forcedKey);
        const Result<RenderPipelineHandle> psoProgOtherDigest =
                cache.GetOrCreateWithForcedKeyForTest(descProgOtherDigest, forcedKey);
        NOVA_CHECK(context, psoProgDirect.IsOk() && psoProgOffscreen.IsOk() && psoProgOtherDigest.IsOk());
        NOVA_CHECK(context, psoProgDirect.Value() != psoLayoutA.Value() &&
                                   psoProgOffscreen.Value() != psoProgDirect.Value() &&
                                   psoProgOtherDigest.Value() != psoProgDirect.Value());
        NOVA_CHECK(context, cache.Size() == 15 && cache.Misses() == 15 && cache.HashCollisions() >= 14);
        NOVA_CHECK(context, cache.GetOrCreateWithForcedKeyForTest(descProgOffscreen, forcedKey).Value() ==
                                   psoProgOffscreen.Value());

        cache.DestroyAllPipelines();
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Bind08PipelineCacheEpochCapacityAndOom(TestContext& context) {
    TestAllocator deviceAlloc1;
    TestAllocator deviceAlloc2;
    TestAllocator deviceAlloc3;
    TestAllocator cacheAlloc;
    TestAllocator growthCacheAlloc;
    TestAllocator oomAlloc;
    {
        auto created1 = MakeDevice(deviceAlloc1.Context());
        auto created2 = MakeDevice(deviceAlloc2.Context());
        auto created3 = MakeDevice(deviceAlloc3.Context());
        NOVA_CHECK(context, created1.IsOk() && created2.IsOk() && created3.IsOk());
        if (created1.IsErr() || created2.IsErr() || created3.IsErr()) {
            return;
        }
        Unique<NullDevice> dev1 = std::move(created1.Value());
        Unique<NullDevice> dev2 = std::move(created2.Value());
        Unique<NullDevice> dev3 = std::move(created3.Value());
        const u32 epoch1 = dev1->GetEpoch();
        const u32 epoch2 = dev2->GetEpoch();
        const u32 epoch3 = dev3->GetEpoch();
        NOVA_CHECK(context, epoch1 != 0 && epoch2 != epoch1 && epoch3 != epoch2 && epoch3 != epoch1);

        VertexBufferLayout vb{0, 16, false};
        VertexAttribute va{0, 0, VertexFormat::Float32x4, 0};
        ColorTargetState color;
        color.format = Format::RGBA8Unorm;

        // 1. In-place epoch reset on the same PipelineCache via ForwardingDevice.
        ForwardingDevice proxy(dev1.Get());

        // Zero-epoch device rejected by Initialize without leaving partial state.
        proxy.SetEpochOverride(true, 0u);
        PipelineCache invalidCache;
        NOVA_CHECK(context, invalidCache.Initialize(cacheAlloc.Context(), proxy).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, !invalidCache.IsInitialized() && invalidCache.DeviceEpoch() == 0 &&
                                   invalidCache.Size() == 0);
        proxy.SetEpochOverride(false, 0u);
        NOVA_CHECK(context, invalidCache.Initialize(AllocatorContext{}, proxy).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, !invalidCache.IsInitialized());

        // Fresh cache Initialize OOM leaves cache completely clean and uninitialized.
        oomAlloc.FailAll();
        NOVA_CHECK(context, invalidCache.Initialize(oomAlloc.Context(), proxy).Code() == ErrorCode::OutOfMemory);
        NOVA_CHECK(context, !invalidCache.IsInitialized() && invalidCache.DeviceEpoch() == 0 &&
                                   invalidCache.Size() == 0 && oomAlloc.ActiveBlocks() == 0);

        // Populate cache on epoch1.
        PipelineCache epochCache;
        NOVA_CHECK(context, epochCache.Initialize(cacheAlloc.Context(), proxy).IsOk());
        NOVA_CHECK(context, epochCache.IsInitialized() && epochCache.DeviceEpoch() == epoch1);
        const Result<ShaderModuleHandle> vs1 = dev1->CreateShaderModule(ShaderDesc(ShaderStage::Vertex));
        const Result<ShaderModuleHandle> fs1 = dev1->CreateShaderModule(ShaderDesc(ShaderStage::Fragment));
        const Result<PipelineLayoutHandle> pl1 = CreateEmptyPipelineLayout(*dev1);
        NOVA_CHECK(context, vs1.IsOk() && fs1.IsOk() && pl1.IsOk());
        if (vs1.IsErr() || fs1.IsErr() || pl1.IsErr()) {
            return;
        }
        ColorTargetState colorMask1 = color;
        colorMask1.writeMask = 0x07;
        ColorTargetState colorMask2 = color;
        colorMask2.writeMask = 0x03;
        RenderPipelineDesc d1a = MakeSimplePipelineDesc(pl1.Value(), vs1.Value(), fs1.Value(), &vb, &va, &color);
        RenderPipelineDesc d1b = MakeSimplePipelineDesc(pl1.Value(), vs1.Value(), fs1.Value(), &vb, &va, &colorMask1);
        RenderPipelineDesc d1c = MakeSimplePipelineDesc(pl1.Value(), vs1.Value(), fs1.Value(), &vb, &va, &colorMask2);
        const Result<RenderPipelineHandle> p1a = epochCache.GetOrCreate(d1a);
        const Result<RenderPipelineHandle> p1b = epochCache.GetOrCreate(d1b);
        const Result<RenderPipelineHandle> p1c = epochCache.GetOrCreate(d1c);
        NOVA_CHECK(context, p1a.IsOk() && p1b.IsOk() && p1c.IsOk());
        NOVA_CHECK(context, epochCache.Size() == 3 && epochCache.Misses() == 3 && epochCache.EpochInvalidations() == 0);

        // Re-Initialize OOM rollback preserves existing initialized cache and entries intact.
        NOVA_CHECK(context, epochCache.Initialize(oomAlloc.Context(), proxy).Code() == ErrorCode::OutOfMemory);
        NOVA_CHECK(context, epochCache.IsInitialized() && epochCache.DeviceEpoch() == epoch1 &&
                                   epochCache.Size() == 3 && epochCache.Misses() == 3);
        NOVA_CHECK(context, epochCache.GetOrCreate(d1a).Value() == p1a.Value() && epochCache.Hits() == 1);

        // Advance proxy in-place from epoch1 -> epoch2: old 3 entries invalidated automatically.
        proxy.SetTarget(dev2.Get());
        const Result<ShaderModuleHandle> vs2 = dev2->CreateShaderModule(ShaderDesc(ShaderStage::Vertex));
        const Result<ShaderModuleHandle> fs2 = dev2->CreateShaderModule(ShaderDesc(ShaderStage::Fragment));
        const Result<PipelineLayoutHandle> pl2 = CreateEmptyPipelineLayout(*dev2);
        NOVA_CHECK(context, vs2.IsOk() && fs2.IsOk() && pl2.IsOk());
        if (vs2.IsErr() || fs2.IsErr() || pl2.IsErr()) {
            return;
        }
        RenderPipelineDesc d2 = MakeSimplePipelineDesc(pl2.Value(), vs2.Value(), fs2.Value(), &vb, &va, &color);
        const Result<RenderPipelineHandle> p2 = epochCache.GetOrCreate(d2);
        NOVA_CHECK(context, p2.IsOk() && p2.Value().DeviceEpoch() == epoch2 && p2.Value() != p1a.Value());
        NOVA_CHECK(context, epochCache.DeviceEpoch() == epoch2 && epochCache.Size() == 1 &&
                                   epochCache.EpochInvalidations() == 1 && epochCache.StaleEvictions() == 3);

        // Advance proxy in-place from epoch2 -> epoch3.
        proxy.SetTarget(dev3.Get());
        const Result<ShaderModuleHandle> vs3 = dev3->CreateShaderModule(ShaderDesc(ShaderStage::Vertex));
        const Result<ShaderModuleHandle> fs3 = dev3->CreateShaderModule(ShaderDesc(ShaderStage::Fragment));
        const Result<PipelineLayoutHandle> pl3 = CreateEmptyPipelineLayout(*dev3);
        NOVA_CHECK(context, vs3.IsOk() && fs3.IsOk() && pl3.IsOk());
        if (vs3.IsErr() || fs3.IsErr() || pl3.IsErr()) {
            return;
        }
        RenderPipelineDesc d3 = MakeSimplePipelineDesc(pl3.Value(), vs3.Value(), fs3.Value(), &vb, &va, &color);
        const Result<RenderPipelineHandle> p3 = epochCache.GetOrCreate(d3);
        NOVA_CHECK(context, p3.IsOk() && p3.Value().DeviceEpoch() == epoch3 && p3.Value() != p2.Value());
        NOVA_CHECK(context, epochCache.DeviceEpoch() == epoch3 && epochCache.Size() == 1 &&
                                   epochCache.EpochInvalidations() == 2 && epochCache.StaleEvictions() == 4);

        // Mid-life drop to invalid epoch 0 clears cache and rejects lookup cleanly.
        proxy.SetEpochOverride(true, 0u);
        NOVA_CHECK(context, epochCache.GetOrCreate(d3).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, epochCache.Size() == 0 && epochCache.StaleEvictions() == 5);
        proxy.SetEpochOverride(false, 0u);
        epochCache.Clear();

        // 2. Bounded capacity exhaustion (maxEntries = 3) + stale-entry reclamation.
        PipelineCache boundedCache;
        NOVA_CHECK(context, boundedCache.Initialize(cacheAlloc.Context(), *dev1, 3).IsOk());
        NOVA_CHECK(context, boundedCache.MaxEntries() == 3 && boundedCache.Size() == 0);
        ColorTargetState capColors[4];
        for (u32 i = 0; i < 4; ++i) {
            capColors[i].format = Format::RGBA8Unorm;
            capColors[i].writeMask = static_cast<u8>(0x01u + i);
        }
        RenderPipelineDesc capDescs[4];
        for (u32 i = 0; i < 4; ++i) {
            capDescs[i] = MakeSimplePipelineDesc(pl1.Value(), vs1.Value(), fs1.Value(), &vb, &va, &capColors[i]);
        }
        const Result<RenderPipelineHandle> c0 = boundedCache.GetOrCreate(capDescs[0]);
        const Result<RenderPipelineHandle> c1 = boundedCache.GetOrCreate(capDescs[1]);
        const Result<RenderPipelineHandle> c2 = boundedCache.GetOrCreate(capDescs[2]);
        NOVA_CHECK(context, c0.IsOk() && c1.IsOk() && c2.IsOk() && boundedCache.Size() == 3);
        // Existing entries still hit when cache is at capacity.
        NOVA_CHECK(context, boundedCache.GetOrCreate(capDescs[0]).Value() == c0.Value() &&
                                   boundedCache.GetOrCreate(capDescs[1]).Value() == c1.Value() &&
                                   boundedCache.GetOrCreate(capDescs[2]).Value() == c2.Value());
        const u64 compilesBeforeFull = dev1->Stats().pipelineCompilations;
        const u64 liveBeforeFull = dev1->Stats().liveResources;
        // 4th distinct pipeline rejected with OutOfCapacity without compiling or leaking a PSO.
        const Result<RenderPipelineHandle> c3Full = boundedCache.GetOrCreate(capDescs[3]);
        NOVA_CHECK(context, c3Full.IsErr() && c3Full.Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(context, boundedCache.Size() == 3 && boundedCache.Misses() == 3 &&
                                   dev1->Stats().pipelineCompilations == compilesBeforeFull &&
                                   dev1->Stats().liveResources == liveBeforeFull);
        // Destroying c1 externally allows stale reclamation to admit c3 within maxEntries=3.
        NOVA_CHECK(context, dev1->DestroyRenderPipeline(c1.Value()).IsOk());
        const Result<RenderPipelineHandle> c3Admitted = boundedCache.GetOrCreate(capDescs[3]);
        NOVA_CHECK(context, c3Admitted.IsOk() && boundedCache.Size() == 3 && boundedCache.Misses() == 4 &&
                                   boundedCache.StaleEvictions() == 1);
        NOVA_CHECK(context, boundedCache.GetOrCreate(capDescs[3]).Value() == c3Admitted.Value());
        boundedCache.DestroyAllPipelines();

        // 3. Cache growth OOM rollback at initial capacity boundary (32) + in-place stale reclamation under OOM.
        PipelineCache growthCache;
        NOVA_CHECK(context, growthCache.Initialize(growthCacheAlloc.Context(), *dev2).IsOk());
        constexpr size_t kInitialCap = 32;
        ColorTargetState manyColors[36];
        RenderPipelineDesc manyDescs[36];
        RenderPipelineHandle manyHandles[36] = {};
        for (size_t i = 0; i < 36; ++i) {
            manyColors[i].format = Format::RGBA8Unorm;
            manyColors[i].writeMask = static_cast<u8>(i & 0x0Fu);
            manyDescs[i] = MakeSimplePipelineDesc(pl2.Value(), vs2.Value(), fs2.Value(), &vb, &va, &manyColors[i]);
            manyDescs[i].primitive.cullMode = static_cast<CullMode>((i >> 4u) % 3u);
        }
        for (size_t i = 0; i < kInitialCap; ++i) {
            const Result<RenderPipelineHandle> h = growthCache.GetOrCreate(manyDescs[i]);
            NOVA_CHECK(context, h.IsOk());
            if (h.IsOk()) {
                manyHandles[i] = h.Value();
            }
        }
        NOVA_CHECK(context, growthCache.Size() == kInitialCap && growthCache.Misses() == kInitialCap);

        // Force OOM on cache allocator at exact growth boundary (32 -> 64).
        growthCacheAlloc.FailAll();
        const u64 oomFailsBeforeHits = growthCacheAlloc.Failures();
        for (size_t i = 0; i < kInitialCap; ++i) {
            const Result<RenderPipelineHandle> hit = growthCache.GetOrCreate(manyDescs[i]);
            NOVA_CHECK(context, hit.IsOk() && hit.Value() == manyHandles[i]);
        }
        NOVA_CHECK(context, growthCacheAlloc.Failures() == oomFailsBeforeHits);

        const u64 dev2CompilesBeforeOom = dev2->Stats().pipelineCompilations;
        const u64 dev2LiveBeforeOom = dev2->Stats().liveResources;
        const Result<RenderPipelineHandle> growthFail = growthCache.GetOrCreate(manyDescs[32]);
        NOVA_CHECK(context, growthFail.IsErr() && growthFail.Code() == ErrorCode::OutOfMemory);
        NOVA_CHECK(context, growthCache.Size() == kInitialCap && growthCache.Misses() == kInitialCap &&
                                   dev2->Stats().pipelineCompilations == dev2CompilesBeforeOom &&
                                   dev2->Stats().liveResources == dev2LiveBeforeOom);

        // Destroy one cached pipeline externally while cache allocator is STILL OOM:
        // stale pruning frees a slot in-place so the 33rd pipeline succeeds with zero allocations.
        NOVA_CHECK(context, dev2->DestroyRenderPipeline(manyHandles[0]).IsOk());
        const Result<RenderPipelineHandle> reclaimedUnderOom = growthCache.GetOrCreate(manyDescs[32]);
        NOVA_CHECK(context, reclaimedUnderOom.IsOk() && growthCache.Size() == kInitialCap &&
                                   growthCache.Misses() == kInitialCap + 1 && growthCache.StaleEvictions() == 1);

        // Re-enable cache allocator: geometric growth admits 34th & 35th pipelines cleanly.
        growthCacheAlloc.AllowAll();
        const Result<RenderPipelineHandle> grown33 = growthCache.GetOrCreate(manyDescs[33]);
        const Result<RenderPipelineHandle> grown34 = growthCache.GetOrCreate(manyDescs[34]);
        NOVA_CHECK(context, grown33.IsOk() && grown34.IsOk() && growthCache.Size() == kInitialCap + 2);
        NOVA_CHECK(context, growthCache.GetOrCreate(manyDescs[33]).Value() == grown33.Value() &&
                                   growthCache.GetOrCreate(manyDescs[34]).Value() == grown34.Value());

        // 4. Device-side OOM during CreateRenderPipeline leaves cache state intact and leak-free.
        const size_t sizeBeforeDevOom = growthCache.Size();
        const u64 missesBeforeDevOom = growthCache.Misses();
        deviceAlloc2.FailAll();
        const Result<RenderPipelineHandle> devOomRes = growthCache.GetOrCreate(manyDescs[35]);
        deviceAlloc2.AllowAll();
        NOVA_CHECK(context, devOomRes.IsErr() && devOomRes.Code() == ErrorCode::OutOfMemory);
        NOVA_CHECK(context, growthCache.Size() == sizeBeforeDevOom && growthCache.Misses() == missesBeforeDevOom);
        NOVA_CHECK(context, growthCache.GetOrCreate(manyDescs[34]).Value() == grown34.Value());

        growthCache.DestroyAllPipelines();
        NOVA_CHECK(context, growthCache.Size() == 0);
    }
    NOVA_CHECK(context, deviceAlloc1.ActiveBlocks() == 0 && deviceAlloc2.ActiveBlocks() == 0 &&
                               deviceAlloc3.ActiveBlocks() == 0 && cacheAlloc.ActiveBlocks() == 0 &&
                               growthCacheAlloc.ActiveBlocks() == 0 && oomAlloc.ActiveBlocks() == 0);
}

} // namespace

void RunBindingTests(TestContext& context) {
    RunCase(context, "BIND-01 bind group layout validation and BackendBindingRemap", Bind01LayoutAndRemapValidation);
    RunCase(context, "BIND-02 immutable bind groups, type mismatch and reference retention",
            Bind02ImmutableBindGroups);
    RunCase(context, "BIND-03 vertex input compilation and stride bounds", Bind03VertexInputCompilation);
    RunCase(context, "BIND-04 blend and depth state validation", Bind04BlendAndDepthState);
    RunCase(context, "BIND-05 pipeline cache reuse and device rebuild invalidation", Bind05PipelineCache);
    RunCase(context, "BIND-06 pipeline layout handle swap invalidation and bind-group layout mismatch",
            Bind06PipelineLayoutSwapAndMismatch);
    RunCase(context, "BIND-07 pipeline cache forced 128-bit hash collisions", Bind07PipelineCacheForcedCollisions);
    RunCase(context, "BIND-08 pipeline cache epoch reset, capacity exhaustion and OOM rollback",
            Bind08PipelineCacheEpochCapacityAndOom);
}

} // namespace nova::rhi::test
