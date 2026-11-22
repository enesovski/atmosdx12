#pragma once

#include "graphics/RenderView.h"
#include "graphics/d3d12/FrameStructuredBuffer.h"
#include "graphics/d3d12/PipelineState.h"
#include "graphics/d3d12/Texture.h"
#include "graphics/lighting/LightingTypes.h"
#include "graphics/lighting/SkyLight.h"

#include <DirectXMath.h>

#include <array>
#include <cstdint>
#include <optional>

namespace atmos
{
    class GraphicsDevice;
    class ShaderCompiler;
    struct RenderScene;

    // Mirrors ReflectionProbeData in shaders/Lighting/ReflectionProbes.hlsli.
    struct ReflectionProbeGpuData
    {
        DirectX::XMFLOAT3 position;
        float intensity;
        DirectX::XMFLOAT3 boxMin;
        float blendDistance;
        DirectX::XMFLOAT3 boxMax;
        uint32_t cubeIndex;
    };

    static_assert(sizeof(ReflectionProbeGpuData) == 48);

    // Box reflection probes (Unity's realtime probes / Unreal's box reflection captures): storage,
    // capture scheduling and filtering. SceneRenderer renders the six faces of a capture with its own
    // passes and hands each face to AddFaceCopy; AddFiltering then turns the raw cube into GGX mips.
    //
    // A probe is (re)captured when it is new or moved, or when the scene key changes (sun, lights,
    // geometry, lighting settings, assets ready), at most one per frame and never while assets load.
    class ReflectionProbes
    {
    public:
        static constexpr uint32_t MaxProbes = 16;
        static constexpr uint32_t Size = SkyLight::SpecularSize;           // probes and sky share the mip/roughness mapping
        static constexpr uint32_t MipCount = SkyLight::SpecularMipCount;
        static constexpr uint32_t CaptureMipCount = 8;                     // 128 -> 1, for filtered importance sampling
        static constexpr float NearPlane = 0.05f;

        ReflectionProbes(GraphicsDevice& device, const ShaderCompiler& compiler);

        // Once per frame: assigns cube slots, writes the probe table and picks the probe to capture.
        // Returns the capture position when a capture runs this frame.
        std::optional<DirectX::XMFLOAT3> Prepare(uint32_t frameIndex, const RenderScene& scene,
                                                 const DirectX::XMFLOAT3& cameraPosition, uint64_t sceneKey);

        // The view of one cube face (D3D face order, matching GetCubeDirection in Lighting/Sampling.hlsli).
        static RenderView GetFaceView(const DirectX::XMFLOAT3& position, uint32_t face);

        // Imports the probe cubes; valid every frame (the probe count is 0 when probes are off).
        ReflectionProbeResources AddToGraph(RenderGraph& graph);

        // Capture steps, only on a frame where Prepare returned a position.
        void AddFaceCopy(RenderGraph& graph, RGTexture faceColor, uint32_t face);
        void AddFiltering(RenderGraph& graph, RGTexture cubeArray);

        void RequestRecapture() { recaptureRequested_ = true; }
        uint32_t GetProbeCount() const { return probeCount_; }
        uint32_t GetPendingCount() const { return pendingCount_; }

    private:
        struct Slot
        {
            uint32_t entity = UINT32_MAX;
            uint64_t capturedKey = 0;
            bool captured = false;
            bool used = false;
        };

        GraphicsDevice& device_;
        Texture cubeArray_;
        Texture captureCube_;
        FrameStructuredBuffer<ReflectionProbeGpuData> probeBuffer_;
        PipelineState copyFacePipeline_;
        PipelineState downsamplePipeline_;
        PipelineState prefilterPipeline_;

        std::array<Slot, MaxProbes> slots_{};
        std::optional<uint32_t> captureSlot_;
        RGTexture captureCubeHandle_;
        uint32_t probeCount_ = 0;
        uint32_t pendingCount_ = 0;
        uint32_t probeBufferIndex_ = 0;
        bool recaptureRequested_ = false;
        bool overflowReported_ = false;
    };
}
