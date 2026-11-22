#pragma once

#include "graphics/d3d12/PipelineState.h"
#include "graphics/lighting/LightingTypes.h"
#include "graphics/passes/GBufferPass.h"
#include "graphics/rendergraph/RenderGraph.h"

namespace atmos
{
    // Screen-space inputs of deferred lighting; invalid handles mean the effect is off.
    struct ScreenSpaceLighting
    {
        RGTexture ambientOcclusion;  // half-resolution GTAO (bent normal, visibility)
        RGTexture reflections;       // SSR (radiance, confidence)
    };

    // Lights every GBuffer pixel in compute (sun + cascaded shadows and contact shadows, clustered
    // local lights with atlas shadows, sky irradiance with GTAO, SSR over probes over sky) and adds
    // the result into scene color.
    class DeferredLightingPass
    {
    public:
        DeferredLightingPass(const GraphicsDevice& device, const ShaderCompiler& compiler);

        void AddToGraph(RenderGraph& graph, const LightingConstants& constants, const LightingResources& lighting,
                        RGTexture depth, const GBufferTargets& gbuffer, RGTexture sceneColor, uint32_t width,
                        uint32_t height, const ScreenSpaceLighting& screenSpace = {},
                        const wchar_t* name = L"Deferred Lighting") const;

    private:
        PipelineState pipeline_;
    };
}
