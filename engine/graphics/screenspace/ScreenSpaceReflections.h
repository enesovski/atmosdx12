#pragma once

#include "graphics/d3d12/PipelineState.h"
#include "graphics/d3d12/Texture.h"
#include "graphics/rendergraph/RenderGraph.h"
#include "graphics/screenspace/DepthPyramid.h"

#include <DirectXMath.h>

#include <array>
#include <cstdint>

namespace atmos
{
    class GraphicsDevice;
    class ShaderCompiler;
    struct GBufferTargets;
    struct RenderSettings;

    // Stochastic screen-space reflections (Stachowiak 2015; AMD FidelityFX SSSR's Hi-Z traversal),
    // shaders/Passes/ScreenSpaceReflections.hlsl:
    //   SSR Trace     half resolution: one GGX VNDF-sampled ray per pixel, traced through the Hi-Z
    //   SSR Resolve   full resolution: the 4 nearest rays re-weighted by this pixel's BRDF / their pdf
    //   SSR Temporal  reprojected history (virtual point for smooth surfaces) with variance clipping
    // Radiance comes from a copy of an earlier frame's lit scene color (AddColorCopy, after transparents),
    // reprojected with the view-projection of the frame it was copied in; frames that show a debug view
    // skip the copy, and the last lit copy keeps serving.
    // Output (RGBA16F at the render size): reflected radiance, confidence (0 = fall back to probes).
    class ScreenSpaceReflections
    {
    public:
        static constexpr DXGI_FORMAT Format = DXGI_FORMAT_R16G16B16A16_FLOAT;

        ScreenSpaceReflections(GraphicsDevice& device, const ShaderCompiler& compiler);

        RGTexture AddToGraph(RenderGraph& graph, RGTexture depth, const DepthPyramidResult& hiZ,
                             const GBufferTargets& gbuffer, uint32_t width, uint32_t height,
                             const RenderSettings& settings, uint32_t frameNumber, bool reset);

        // Keeps this frame's lit scene color for later frames' reflections. `viewProjection` is the
        // unjittered camera of this frame.
        void AddColorCopy(RenderGraph& graph, RGTexture sceneColor, const DirectX::XMFLOAT4X4& viewProjection);

    private:
        void EnsureTextures(uint32_t width, uint32_t height);

        GraphicsDevice& device_;
        PipelineState tracePipeline_;
        PipelineState resolvePipeline_;
        PipelineState temporalPipeline_;
        std::array<Texture, 2> history_;
        Texture previousColor_;
        DirectX::XMFLOAT4X4 colorViewProjection_{};  // the camera previousColor_ was rendered with
        uint32_t current_ = 0;
        bool historyValid_ = false;
        bool previousColorValid_ = false;
    };
}
