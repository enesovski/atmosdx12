#pragma once

#include "graphics/d3d12/PipelineState.h"
#include "graphics/rendergraph/RenderGraph.h"

#include <dxgiformat.h>

#include <cstdint>

namespace atmos
{
    class GraphicsDevice;
    class ShaderCompiler;
    struct RenderSettings;

    // Mirrors the TonemapMode values in shaders/Passes/Tonemap.hlsl.
    enum class TonemapMode : uint32_t
    {
        Display,      // bloom, exposure, white balance, grading, AgX/ACES
        Passthrough,  // debug views show raw values
        Exposure,     // luminance heat map after exposure
    };

    struct TonemapInputs
    {
        RGTexture hdr;       // any size; sampled bilinearly
        RGTexture bloom;     // optional
        uint32_t bloomLevels = 1;  // the bloom texture holds this many levels summed
        RGBuffer exposure;   // AutoExposure state; unused in Passthrough
        TonemapMode mode = TonemapMode::Display;
    };

    // The display transform into the output (an sRGB-encoded RGBA8 target), drawn fullscreen.
    class TonemapPass
    {
    public:
        TonemapPass(const GraphicsDevice& device, const ShaderCompiler& compiler, DXGI_FORMAT outputFormat);

        void AddToGraph(RenderGraph& graph, const TonemapInputs& inputs, const RenderSettings& settings,
                        uint32_t frameNumber, RGTexture output) const;

    private:
        PipelineState pipeline_;
    };
}
