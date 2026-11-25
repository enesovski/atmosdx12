#pragma once

#include "graphics/d3d12/PipelineState.h"
#include "graphics/d3d12/Texture.h"
#include "graphics/rendergraph/RenderGraph.h"

#include <array>
#include <cstdint>
#include <string>

namespace atmos
{
    class GraphicsDevice;
    class ShaderCompiler;

    // Temporal accumulation plus an edge-aware a-trous filter for one-ray-per-pixel signals
    // (shaders/Passes/RayTracingDenoiser.hlsl). Each effect owns one, with its own history.
    class RayTracingDenoiser
    {
    public:
        static constexpr DXGI_FORMAT Format = DXGI_FORMAT_R16G16B16A16_FLOAT;

        RayTracingDenoiser(GraphicsDevice& device, const ShaderCompiler& compiler, std::wstring name);

        // Returns the denoised signal (RGBA16F, render size). `normals` is GBuffer B. `outputPower`
        // raises the result's w (RT AO applies its visibility exponent after filtering).
        RGTexture AddToGraph(RenderGraph& graph, RGTexture noisy, RGTexture depth, RGTexture normals, RGTexture velocity,
                             uint32_t width, uint32_t height, bool reset, float outputPower = 1.0f);

    private:
        void EnsureTextures(uint32_t width, uint32_t height);

        GraphicsDevice& device_;
        std::wstring name_;
        PipelineState temporalPipeline_;
        PipelineState atrousPipeline_;
        std::array<Texture, 2> history_;  // accumulated signal
        std::array<Texture, 2> meta_;     // history length, linear depth
        uint32_t current_ = 0;
        bool historyValid_ = false;
    };
}
