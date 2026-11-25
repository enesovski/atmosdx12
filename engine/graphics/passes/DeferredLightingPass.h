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
        RGTexture ambientOcclusion;  // GTAO (half resolution) or RT AO (full): bent normal, visibility
        RGTexture reflections;       // SSR or RT reflections (radiance, confidence)
        RGTexture shadowMask;        // RT shadows: sun, three local lights
        RGTexture globalIllumination;  // SSGI (radiance, confidence), the fallback without DDGI
    };

    // Lights every GBuffer pixel in compute and adds the result into scene color.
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
