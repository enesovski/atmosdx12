#pragma once

#include "graphics/d3d12/PipelineState.h"
#include "graphics/rendergraph/RenderGraph.h"

#include <cstdint>

namespace atmos
{
    class GraphicsDevice;
    class ShaderCompiler;

    struct BloomResult
    {
        RGTexture texture;    // half the input size; invalid if the input is too small
        uint32_t levels = 0;  // how many levels were summed into it
    };

    // Physically based bloom (shaders/Passes/Bloom.hlsl): a downsample chain of up to MaxLevels
    // half-size textures, then tent upsamples that add each level back. The tonemapper mixes the
    // average of the levels in.
    class Bloom
    {
    public:
        static constexpr uint32_t MaxLevels = 6;
        static constexpr uint32_t MinLevelSize = 8;

        Bloom(const GraphicsDevice& device, const ShaderCompiler& compiler);

        BloomResult AddToGraph(RenderGraph& graph, RGTexture input, uint32_t width, uint32_t height) const;

    private:
        PipelineState downsamplePipeline_;
        PipelineState upsamplePipeline_;
    };
}
