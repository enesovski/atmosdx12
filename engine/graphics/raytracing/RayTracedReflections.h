#pragma once

#include "graphics/d3d12/PipelineState.h"
#include "graphics/raytracing/RayTracingInputs.h"

namespace atmos
{
    class ScreenSpaceReflections;

    // Ray-traced reflections: the SSR trace's sampling with real rays and hit lighting
    // (shaders/Passes/RayTracedReflections.hlsl), filtered by SSR's resolve and temporal passes.
    // Output: the same reflection texture SSR produces (radiance, confidence).
    class RayTracedReflections
    {
    public:
        RayTracedReflections(GraphicsDevice& device, const ShaderCompiler& compiler);

        RGTexture AddToGraph(RenderGraph& graph, const RayTracingInputs& inputs, ScreenSpaceReflections& filters,
                             float maxRoughness);

    private:
        PipelineState tracePipeline_;
    };
}
