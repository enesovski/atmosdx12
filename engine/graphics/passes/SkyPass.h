#pragma once

#include "graphics/d3d12/PipelineState.h"
#include "graphics/rendergraph/RenderGraph.h"

namespace atmos
{
    class GraphicsDevice;
    class ShaderCompiler;
    struct SkyEnvironment;

    // Procedural sky on the far plane, drawn only where no geometry wrote depth.
    class SkyPass
    {
    public:
        SkyPass(const GraphicsDevice& device, const ShaderCompiler& compiler);

        // `sunDisk` off for reflection-probe captures: the sun reaches surfaces as a direct light.
        void AddToGraph(RenderGraph& graph, const SkyEnvironment& sky, RGTexture depth, RGTexture sceneColor,
                        bool sunDisk = true, const wchar_t* name = L"Sky") const;

    private:
        PipelineState pipeline_;
    };
}
