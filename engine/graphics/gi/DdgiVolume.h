#pragma once

#include "graphics/d3d12/Buffer.h"
#include "graphics/d3d12/PipelineState.h"
#include "graphics/d3d12/Texture.h"
#include "graphics/lighting/LightingTypes.h"
#include "graphics/rendergraph/RenderGraph.h"

#include <DirectXMath.h>

#include <cstdint>
#include <random>

namespace atmos
{
    class GpuScene;
    class GraphicsDevice;
    class RayTracingScene;
    class ShaderCompiler;
    struct RenderSettings;

    // DDGI (Majercik et al. 2019): a probe grid fitted to the scene's bounds, updated every frame with
    // ray queries (shaders/Passes/DDGI.hlsl). Each probe keeps octahedral maps of irradiance and of the
    // distance to the nearest surface; lit passes interpolate the eight probes around a point, weighted
    // by visibility so light does not leak through walls (shaders/Lighting/DDGI.hlsli). Probes are lit
    // with last frame's probes, so bounces accumulate over frames. Needs ray tracing.
    class DdgiVolume
    {
    public:
        static constexpr uint32_t MaxProbes = 16384;
        static constexpr uint32_t IrradianceTexels = 6;  // interior, per probe; +2 for the border
        static constexpr uint32_t DistanceTexels = 14;

        DdgiVolume(GraphicsDevice& device, const ShaderCompiler& compiler);

        // CPU: fits the grid to the scene (a new grid restarts the probes) and picks this frame's ray
        // rotation. Returns false without geometry.
        bool Prepare(const GpuScene& gpuScene, const RenderSettings& settings);

        // The volume's fields of the lighting constants (origin, spacing, counts, biases).
        void WriteConstants(LightingConstants& constants) const;

        // Traces, blends and updates the probes; returns the volume for the lit passes after it.
        // `lighting` must not contain the volume yet; the trace reads the previous frame's probes itself.
        DdgiResources AddToGraph(RenderGraph& graph, const RayTracingScene& scene, const GpuScene& gpuScene, RGBuffer tlas,
                                 const LightingConstants& constants, const LightingResources& lighting);

        // The GI Probes show flag: one sphere per probe, shaded by its irradiance, depth-tested.
        void AddProbeView(RenderGraph& graph, const LightingConstants& constants, const LightingResources& lighting,
                          RGTexture depth, RGTexture sceneColor) const;

        uint32_t GetProbeCount() const { return counts_.x * counts_.y * counts_.z; }
        const DirectX::XMUINT3& GetCounts() const { return counts_; }

        // Changes when the grid restarts and again once its probes have had time to converge, so
        // reflection probes recapture with settled GI.
        uint32_t GetRevision() const { return revision_; }

    private:
        void Recreate();

        GraphicsDevice& device_;
        PipelineState tracePipeline_;
        PipelineState blendIrradiancePipeline_;
        PipelineState blendDistancePipeline_;
        PipelineState updateProbesPipeline_;
        PipelineState probeViewPipeline_;

        Texture irradiance_;
        Texture distance_;
        Buffer probeData_;

        DirectX::XMUINT3 counts_{ 0, 0, 0 };
        DirectX::XMFLOAT3 origin_{};
        DirectX::XMFLOAT3 spacing_{};
        DirectX::XMFLOAT4 rotation_{ 0.0f, 0.0f, 0.0f, 1.0f };
        uint32_t raysPerProbe_ = 128;
        float hysteresis_ = 0.97f;
        bool relocation_ = true;
        bool reset_ = true;
        uint32_t framesSinceReset_ = 0;
        uint32_t revision_ = 0;
        std::mt19937 random_{ 1234 };
    };
}
