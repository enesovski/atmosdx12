#pragma once

#include "graphics/d3d12/PipelineState.h"
#include "graphics/d3d12/Texture.h"
#include "graphics/rendergraph/RenderGraph.h"

#include <array>
#include <cstdint>

namespace atmos
{
    class GraphicsDevice;
    class ShaderCompiler;
    struct RenderSettings;

    // Half-resolution GTAO (see shaders/Passes/GTAO.hlsl): trace, 4x4 denoise, temporal. Outputs
    // RGBA16F bent normal + visibility, which deferred lighting upsamples. Owns the history.
    class AmbientOcclusion
    {
    public:
        static constexpr DXGI_FORMAT Format = DXGI_FORMAT_R16G16B16A16_FLOAT;

        AmbientOcclusion(GraphicsDevice& device, const ShaderCompiler& compiler);

        // `normals` is GBuffer B. `reset` discards the history (camera cut).
        RGTexture AddToGraph(RenderGraph& graph, RGTexture depth, RGTexture normals, RGTexture velocity, uint32_t width,
                             uint32_t height, const RenderSettings& settings, uint32_t frameNumber, bool reset);

    private:
        void EnsureHistory(uint32_t width, uint32_t height);

        GraphicsDevice& device_;
        PipelineState gtaoPipeline_;
        PipelineState denoisePipeline_;
        PipelineState temporalPipeline_;
        std::array<Texture, 2> history_;
        uint32_t current_ = 0;
        bool historyValid_ = false;
    };
}
