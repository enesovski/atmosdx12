#pragma once

#include "graphics/d3d12/PipelineState.h"
#include "graphics/d3d12/Texture.h"
#include "graphics/rendergraph/RenderGraph.h"
#include "graphics/screenspace/DepthPyramid.h"

#include <DirectXMath.h>

#include <array>
#include <cstdint>
#include <string>

namespace atmos
{
    class GraphicsDevice;
    class ShaderCompiler;
    struct GBufferTargets;
    struct RenderSettings;

    enum class ScreenSpaceTraceMode
    {
        Reflections,         // GGX rays: SSR
        GlobalIllumination,  // cosine rays: SSGI (one diffuse bounce from what is on screen)
    };

    // Stochastic SSR (see shaders/Passes/ScreenSpaceReflections.hlsl): trace, resolve, temporal.
    // The GlobalIllumination mode traces diffuse rays and returns the resolve, unfiltered: SSGI is
    // denoised like ray-traced AO (RayTracingDenoiser).
    // Radiance comes from the last lit frame's color copy (AddColorCopy; debug views skip it).
    // Output RGBA16F: radiance, confidence (0 = fall back to probes).
    class ScreenSpaceReflections
    {
    public:
        static constexpr DXGI_FORMAT Format = DXGI_FORMAT_R16G16B16A16_FLOAT;

        ScreenSpaceReflections(GraphicsDevice& device, const ShaderCompiler& compiler,
                               ScreenSpaceTraceMode mode = ScreenSpaceTraceMode::Reflections);

        RGTexture AddToGraph(RenderGraph& graph, RGTexture depth, const DepthPyramidResult& hiZ,
                             const GBufferTargets& gbuffer, uint32_t width, uint32_t height,
                             const RenderSettings& settings, uint32_t frameNumber, bool reset);

        // Ray-traced reflections reuse resolve and temporal: `rays` hold hit positions and pdfs
        // (RGBA32F, half resolution), `radiance` what each ray saw.
        RGTexture AddRayTracedFiltering(RenderGraph& graph, RGTexture depth, const GBufferTargets& gbuffer, RGTexture rays,
                                        RGTexture radiance, uint32_t width, uint32_t height, float maxRoughness,
                                        uint32_t frameNumber, bool reset);

        // Keeps this frame's lit scene color for later frames' reflections. `viewProjection` is the
        // unjittered camera of this frame.
        void AddColorCopy(RenderGraph& graph, RGTexture sceneColor, const DirectX::XMFLOAT4X4& viewProjection);

    private:
        struct FilterParameters
        {
            uint32_t frameNumber;
            float maxRoughness;
            float thickness;
            bool reset;
            bool rayTraced;
        };

        void EnsureTextures(uint32_t width, uint32_t height);
        RGTexture AddFiltering(RenderGraph& graph, RGTexture depth, const GBufferTargets& gbuffer, RGTexture rays,
                               RGTexture radiance, uint32_t width, uint32_t height, const FilterParameters& parameters);

        GraphicsDevice& device_;
        ScreenSpaceTraceMode mode_;
        std::wstring name_;  // "SSR" or "SSGI", for passes and textures
        PipelineState tracePipeline_;
        PipelineState resolvePipeline_;
        PipelineState temporalPipeline_;
        std::array<Texture, 2> history_;
        Texture previousColor_;
        DirectX::XMFLOAT4X4 colorViewProjection_{};  // the camera previousColor_ was rendered with
        uint32_t current_ = 0;
        bool historyValid_ = false;
        bool previousColorValid_ = false;
    };
}
