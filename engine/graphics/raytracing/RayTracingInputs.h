#pragma once

#include "graphics/lighting/LightingTypes.h"
#include "graphics/passes/GBufferPass.h"
#include "graphics/rendergraph/RenderGraph.h"

#include <cstdint>

namespace atmos
{
    class GpuScene;
    class RayTracingScene;

    // What a ray-traced effect needs from the frame: the scene, the lighting it shades hits with,
    // and the GBuffer its rays start from.
    struct RayTracingInputs
    {
        const RayTracingScene* scene = nullptr;
        const GpuScene* gpuScene = nullptr;
        RGBuffer tlas;
        LightingConstants lightingConstants{};
        LightingResources lighting;
        RGTexture depth;
        GBufferTargets gbuffer;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t frameNumber = 0;
        float pixelSpread = 0.0f;  // radians per render pixel, for ray cones
        bool resetHistory = false;
        bool denoise = true;
    };

    // Declares what every ray-tracing pass reads: the TLAS, the lighting inputs and the GBuffer.
    void DeclareRayTracingReads(RGBuilder& builder, const RayTracingInputs& inputs);
}
