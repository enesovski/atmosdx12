#pragma once

#include "graphics/d3d12/PipelineState.h"
#include "graphics/rendergraph/RenderGraph.h"

#include <cstdint>

namespace atmos
{
    class GraphicsDevice;
    class ShaderCompiler;

    struct DepthPyramidResult
    {
        RGTexture texture;     // R32G32_FLOAT: closest (max, reverse-Z), farthest (min)
        uint32_t width = 0;    // mip 0, a multiple of 2^(MipCount - 1); the render size plus padding
        uint32_t height = 0;
    };

    // Hierarchical depth (Hi-Z): mip 0 is the depth buffer, every further mip halves it exactly and
    // keeps the closest and farthest depth of its 2x2 cell (shaders/Passes/DepthPyramid.hlsl).
    // SSR traces against the closest depth; GPU occlusion culling (Phase 10) will use the farthest.
    // The padding beyond the render size is depth 0 (sky), which occludes nothing.
    class DepthPyramid
    {
    public:
        static constexpr uint32_t MipCount = 8;
        static constexpr DXGI_FORMAT Format = DXGI_FORMAT_R32G32_FLOAT;

        DepthPyramid(const GraphicsDevice& device, const ShaderCompiler& compiler);

        DepthPyramidResult AddToGraph(RenderGraph& graph, RGTexture depth, uint32_t width, uint32_t height) const;

    private:
        PipelineState copyPipeline_;
        PipelineState downsamplePipeline_;
    };
}
