#pragma once

#include "graphics/d3d12/PipelineState.h"
#include "graphics/d3d12/Texture.h"
#include "graphics/raytracing/RayTracingInputs.h"

#include <cstdint>

namespace atmos
{
    struct RenderSettings;
    struct SkyEnvironment;

    // The reference path tracer (shaders/Passes/PathTracer.hlsl): one path per pixel per frame,
    // accumulated while nothing changes, written into scene color for the usual exposure, bloom and
    // tonemapping. Also draws the Ray Tracing Instances view.
    class PathTracer
    {
    public:
        PathTracer(GraphicsDevice& device, const ShaderCompiler& compiler);

        // `sceneKey` changes whenever anything visible changes; a new key restarts accumulation.
        void AddToGraph(RenderGraph& graph, const RayTracingInputs& inputs, const RenderSettings& settings,
                        const SkyEnvironment& sky, uint64_t sceneKey, RGTexture sceneColor);

        void AddInstancesView(RenderGraph& graph, const RayTracingInputs& inputs, RGTexture sceneColor) const;

        uint32_t GetSampleCount() const { return sampleCount_; }

    private:
        void EnsureAccumulation(uint32_t width, uint32_t height);

        GraphicsDevice& device_;
        PipelineState pathTracePipeline_;
        PipelineState instancesPipeline_;
        Texture accumulation_;
        uint64_t sceneKey_ = 0;
        uint32_t sampleCount_ = 0;
    };
}
