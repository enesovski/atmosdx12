#pragma once

#include "graphics/d3d12/PipelineState.h"
#include "graphics/d3d12/Texture.h"
#include "graphics/rendergraph/RenderGraph.h"

#include <array>
#include <cstdint>

namespace atmos
{
    class GraphicsDevice;
    class ShaderCompiler;

    // Temporal anti-aliasing and upsampling (shaders/Passes/TemporalAA.hlsl). Owns the two history
    // textures at the output resolution and ping-pongs between them; the resolved image is the
    // input of the rest of the post chain.
    class TemporalAA
    {
    public:
        TemporalAA(GraphicsDevice& device, const ShaderCompiler& compiler);

        // Returns the anti-aliased image at the output size. `reset` discards the history (camera
        // cut, TAA switched on); a new output size does so too.
        RGTexture AddToGraph(RenderGraph& graph, RGTexture sceneColor, RGTexture depth, RGTexture velocity,
                             uint32_t outputWidth, uint32_t outputHeight, bool reset);

    private:
        void EnsureHistory(uint32_t width, uint32_t height);

        GraphicsDevice& device_;
        PipelineState pipeline_;
        std::array<Texture, 2> history_;
        uint32_t current_ = 0;
        bool historyValid_ = false;
    };
}
