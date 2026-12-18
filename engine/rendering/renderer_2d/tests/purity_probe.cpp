#include <cstdint>

#include "memory/allocator.hpp"
#include "renderer2d.hpp"
#include "rhi.hpp"

int main() {
    nova::HeapAllocator allocator;
    nova::AllocatorContext ctx = nova::MakeAllocatorContext(allocator);

    nova::render::Graphics2D graphics;
    if (graphics.Initialize(ctx, 32, 64, 96).IsErr()) {
        return 1;
    }

    nova::render::CanvasComposer composer;
    if (composer.RegisterWorldCanvas(1u, 1u, 0).IsErr() || composer.RegisterScreenCanvas(2u, 1u, 100).IsErr()) {
        return 2;
    }

    nova::render::Batcher2D batcher;
    if (batcher.Initialize(ctx, 32, 64, 96).IsErr()) {
        return 3;
    }

    nova::render::DebugDraw2D debugDraw;
    if (debugDraw.Initialize(ctx, 32, 64).IsErr()) {
        return 4;
    }

    const nova::render::Instance2DVertexLayoutSpec instSpec = nova::render::MakeInstance2DVertexLayout();
    if (nova::render::ValidateInstance2DLayout(instSpec.Desc()).IsErr()) {
        return 5;
    }
    const nova::render::Vertex2DVertexLayoutSpec vertSpec = nova::render::MakeVertex2DVertexLayout();
    if (nova::render::ValidateVertex2DLayout(vertSpec.Desc()).IsErr()) {
        return 6;
    }

    const nova::rhi::TextureHandle fakeTex = nova::rhi::MakeHandle<nova::rhi::TextureTag>(1u, 1u, 1u);
    if (composer.ActivateCanvas(graphics, 1u).IsErr()) {
        return 7;
    }
    if (graphics.DrawImage(fakeTex, nova::Rect2(nova::Vec2(0.0f, 0.0f), nova::Vec2(1.0f, 1.0f)),
                           nova::Rect2(nova::Vec2(0.0f, 0.0f), nova::Vec2(32.0f, 32.0f)), 0.0f, 0.0f,
                           nova::render::PackRGBA8(255u, 255u, 255u, 255u))
            .IsErr()) {
        return 8;
    }

    nova::render::BatcherConfig cfg;
    if (batcher.Compile(graphics, cfg).IsErr()) {
        return 9;
    }
    if (batcher.Batches().Size() != 1u || batcher.Stats().instanceCount != 1u) {
        return 10;
    }
    nova::render::MaterialSlotTable2D materials;
    if (materials.Initialize(ctx, 8u).IsErr()) {
        return 11;
    }
    const nova::render::Camera2DUboData ortho = nova::render::BuildScreenOrthoCameraUbo2D(1280.0f, 720.0f, true);
    if (ortho.flipV != 1.0f || nova::render::MakeBlendState2D(nova::render::BlendMode2D::Multiply).enabled != true) {
        return 12;
    }
    return 0;
}
