#pragma once

#include "graphics/d3d12/PipelineState.h"
#include "graphics/lighting/LightingTypes.h"
#include "graphics/raytracing/RayTracingDenoiser.h"
#include "graphics/raytracing/RayTracingInputs.h"

#include <array>
#include <cstdint>

namespace atmos
{
    // Soft shadows from the sun's disk and three local lights' bulbs, one ray each per pixel
    // (shaders/Passes/RayTracedShadows.hlsl), then denoised. Deferred lighting reads the mask in
    // place of the cascades and those lights' atlas tiles.
    class RayTracedShadows
    {
    public:
        RayTracedShadows(GraphicsDevice& device, const ShaderCompiler& compiler);

        // `lights`: indices into the light buffer (NoShadowView where unused).
        RGTexture AddToGraph(RenderGraph& graph, const RayTracingInputs& inputs,
                             const std::array<uint32_t, RayTracedShadowLights>& lights, float sunAngularDiameterDegrees);

    private:
        PipelineState tracePipeline_;
        RayTracingDenoiser denoiser_;
    };
}
