#pragma once

#include "graphics/passes/DepthPipelines.h"
#include "graphics/rendergraph/RenderGraph.h"

namespace atmos
{
    // Writes camera depth for visible opaque and masked geometry, so later passes shade each pixel once.
    class DepthPrepass
    {
    public:
        DepthPrepass(const GraphicsDevice& device, const ShaderCompiler& compiler);

        // `viewIndex` selects the view in the view buffer (0: the camera; probe faces use their own).
        void AddToGraph(RenderGraph& graph, const GpuScene& scene, const DrawList& drawList, uint32_t viewBufferIndex,
                        RGTexture depth, uint32_t viewIndex = 0, const wchar_t* name = L"Depth Prepass") const;

    private:
        DepthPipelines pipelines_;
    };
}
