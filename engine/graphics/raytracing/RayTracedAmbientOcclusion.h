#pragma once

#include "graphics/d3d12/PipelineState.h"
#include "graphics/raytracing/RayTracingDenoiser.h"
#include "graphics/raytracing/RayTracingInputs.h"

namespace atmos
{
    // Ray-traced AO: one cosine ray per pixel at full resolution, denoised (shaders/Passes/
    // RayTracedAmbientOcclusion.hlsl). Same output layout as GTAO (bent normal, visibility), so deferred
    // lighting, bent normals and specular occlusion work unchanged.
    class RayTracedAmbientOcclusion
    {
    public:
        RayTracedAmbientOcclusion(GraphicsDevice& device, const ShaderCompiler& compiler);

        // `power` is the visibility exponent shared with GTAO (applied after denoising).
        RGTexture AddToGraph(RenderGraph& graph, const RayTracingInputs& inputs, float radius, float power);

    private:
        PipelineState tracePipeline_;
        RayTracingDenoiser denoiser_;
    };
}
