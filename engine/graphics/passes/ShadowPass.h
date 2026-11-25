#pragma once

#include "graphics/passes/DepthPipelines.h"
#include "graphics/rendergraph/RenderGraph.h"

#include <span>
#include <vector>

namespace atmos
{
    struct ShadowView;

    // Shadow depth: one pass per sun cascade and one for all atlas tiles. Cascades disable depth
    // clip so casters behind the near plane are pancaked onto it.
    class ShadowPass
    {
    public:
        ShadowPass(const GraphicsDevice& device, const ShaderCompiler& compiler);

        // `drawLists` is parallel to `views`. Returns invalid handles for features with no views.
        void AddToGraph(RenderGraph& graph, const GpuScene& scene, std::span<const ShadowView> views,
                        std::span<const DrawList> drawLists, uint32_t viewBufferIndex, uint32_t cascadeResolution,
                        RGTexture& cascadeShadowMap, RGTexture& shadowAtlas) const;

    private:
        DepthPipelines cascadePipelines_;
        DepthPipelines atlasPipelines_;
    };
}
