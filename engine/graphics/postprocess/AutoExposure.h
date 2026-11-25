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

    // Histogram eye adaptation. Owns the persistent state buffer; its second float is the exposure
    // the tonemapper applies (2^compensation in manual mode).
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
