#pragma once

#include "graphics/d3d12/Buffer.h"
#include "graphics/d3d12/PipelineState.h"
#include "graphics/rendergraph/RenderGraph.h"

#include <cstdint>

namespace atmos
{
    class GraphicsDevice;
    class ShaderCompiler;
    struct RenderSettings;

    // Eye adaptation (shaders/Passes/AutoExposure.hlsl): a luminance histogram of the post-chain input,
    // averaged between percentiles and adapted over time. Owns the persistent state buffer whose
    // second float is the exposure multiplier the tonemapper applies (manual mode writes 2^compensation).
    class AutoExposure
    {
    public:
        AutoExposure(GraphicsDevice& device, const ShaderCompiler& compiler);

        // Returns the state buffer for the tonemapper. `reset` jumps straight to the target.
        RGBuffer AddToGraph(RenderGraph& graph, RGTexture input, uint32_t width, uint32_t height,
                            const RenderSettings& settings, float deltaSeconds, bool reset);

    private:
        Buffer state_;
        PipelineState clearPipeline_;
        PipelineState histogramPipeline_;
        PipelineState adaptPipeline_;
        bool stateValid_ = false;
    };
}
