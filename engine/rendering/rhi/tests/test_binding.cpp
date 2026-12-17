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

} // namespace

void RunBindingTests(TestContext& context) {
    RunCase(context, "BIND-01 bind group layout validation and BackendBindingRemap", Bind01LayoutAndRemapValidation);
    RunCase(context, "BIND-02 immutable bind groups, type mismatch and reference retention",
            Bind02ImmutableBindGroups);
    RunCase(context, "BIND-03 vertex input compilation and stride bounds", Bind03VertexInputCompilation);
    RunCase(context, "BIND-04 blend and depth state validation", Bind04BlendAndDepthState);
    RunCase(context, "BIND-05 pipeline cache reuse and device rebuild invalidation", Bind05PipelineCache);
}

} // namespace nova::rhi::test
