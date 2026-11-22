#pragma once

#include "graphics/d3d12/PipelineState.h"
#include "graphics/rendergraph/RenderGraph.h"

#include <cstdint>

namespace atmos
{
    class GpuScene;
    class GraphicsDevice;
    class ShaderCompiler;
    struct DrawList;

    struct GBufferTargets
    {
        RGTexture a;         // base color, occlusion
        RGTexture b;         // octahedral normal, shading model
        RGTexture c;         // metallic, roughness
        RGTexture velocity;  // screen-space motion (UV units, current - previous)
    };

    // Writes material properties for deferred lighting (layout in shaders/Scene/GBuffer.hlsli),
    // emissive straight into scene color, and motion vectors. Uses EQUAL depth against the prepass.
    // Sky pixels keep a cleared velocity; TAA reprojects them from depth.
    class GBufferPass
    {
    public:
        static constexpr DXGI_FORMAT FormatA = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        static constexpr DXGI_FORMAT FormatB = DXGI_FORMAT_R10G10B10A2_UNORM;
        static constexpr DXGI_FORMAT FormatC = DXGI_FORMAT_R8G8B8A8_UNORM;
        static constexpr DXGI_FORMAT VelocityFormat = DXGI_FORMAT_R16G16_FLOAT;

        GBufferPass(const GraphicsDevice& device, const ShaderCompiler& compiler);

        GBufferTargets AddToGraph(RenderGraph& graph, const GpuScene& scene, const DrawList& drawList,
                                  uint32_t viewBufferIndex, RGTexture depth, RGTexture sceneColor, uint32_t width,
                                  uint32_t height, uint32_t viewIndex = 0, const wchar_t* name = L"GBuffer") const;

    private:
        PipelineState singleSidedPipeline_;
        PipelineState doubleSidedPipeline_;
    };
}
