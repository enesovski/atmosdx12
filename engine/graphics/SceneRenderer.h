#pragma once

#include "graphics/GpuScene.h"
#include "graphics/ShaderInterop.h"
#include "graphics/lighting/LightSetup.h"
#include "graphics/lighting/ReflectionProbes.h"
#include "graphics/lighting/SkyLight.h"
#include "graphics/passes/DeferredLightingPass.h"
#include "graphics/passes/DepthPrepass.h"
#include "graphics/passes/EditorOverlayPass.h"
#include "graphics/passes/GBufferPass.h"
#include "graphics/passes/LightClusteringPass.h"
#include "graphics/passes/ShadowPass.h"
#include "graphics/passes/SkyPass.h"
#include "graphics/passes/TransparentPass.h"
#include "graphics/postprocess/AutoExposure.h"
#include "graphics/postprocess/Bloom.h"
#include "graphics/postprocess/TemporalAA.h"
#include "graphics/gi/DdgiVolume.h"
#include "graphics/postprocess/TonemapPass.h"
#include "graphics/raytracing/PathTracer.h"
#include "graphics/raytracing/RayTracedAmbientOcclusion.h"
#include "graphics/raytracing/RayTracedReflections.h"
#include "graphics/raytracing/RayTracedShadows.h"
#include "graphics/raytracing/RayTracingScene.h"
#include "graphics/screenspace/AmbientOcclusion.h"
#include "graphics/screenspace/DepthPyramid.h"
#include "graphics/screenspace/ScreenSpaceReflections.h"

#include <DirectXMath.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace atmos
{
    struct RenderScene;
    struct RenderView;

    struct SceneRenderStats
    {
        GpuSceneStats scene;
        uint32_t visibleDraws = 0;
        uint32_t lights = 0;
        uint32_t shadowedLights = 0;
        uint32_t shadowViews = 0;
        uint32_t shadowDraws = 0;
        uint32_t reflectionProbes = 0;       // captured and in use
        uint32_t reflectionProbesPending = 0;  // waiting for a capture
        bool rayTracingSupported = false;
        RayTracingSceneStats rayTracing;
        uint32_t pathTracingSamples = 0;     // accumulated so far (Path Tracing view)
        uint32_t giProbes = 0;               // DDGI probes (0: no volume this frame)
        DirectX::XMUINT3 giProbeCounts{};
    };

    // Called right after tonemapping with the output texture (before editor overlays), e.g. to copy it.
    using PostTonemapHook = std::function<void(RenderGraph&, RGTexture output)>;

    // Deferred renderer for one camera.
    //   Prepare()   CPU: jitter, draws, lights, shadow views, probe scheduling, culling, view constants
    //   AddPasses() GPU: shadows, light grid, probe capture, prepass, GBuffer, Hi-Z, GTAO, SSR,
    //               lighting, sky, transparents; then TAA, exposure, bloom, tonemap, editor overlays
    class SceneRenderer
    {
    public:
        SceneRenderer(GraphicsDevice& device, const ShaderCompiler& compiler);

        // `view` is unjittered; TAA jitter is applied here. Returns the constants to bind for the frame.
        ViewConstants Prepare(uint32_t frameIndex, const RenderScene& scene, const RenderView& view, uint32_t renderWidth,
                              uint32_t renderHeight, uint32_t outputWidth, uint32_t outputHeight);
        void AddPasses(RenderGraph& graph, const RenderScene& scene, RGTexture output,
                       const PostTonemapHook& postTonemap = {});

        const SceneRenderStats& GetStats() const { return stats_; }
        void RequestSkyLightRecapture() { skyLight_.RequestRecapture(); }
        void RequestReflectionProbeRecapture() { reflectionProbes_.RequestRecapture(); }

    private:
        bool IsCameraCut(const RenderView& view) const;
        void PrepareProbeCapture(const DirectX::XMFLOAT3& capturePosition);
        void AddProbeCapture(RenderGraph& graph, const RenderScene& scene, const LightingResources& lighting,
                             RGTexture probeCubes);
        void AddPostProcessing(RenderGraph& graph, const RenderScene& scene, RGTexture sceneColor, RGTexture depth,
                               RGTexture velocity, RGTexture output, const PostTonemapHook& postTonemap);
        void AddPathTracing(RenderGraph& graph, const RenderScene& scene, RGTexture output, const PostTonemapHook& postTonemap);
        RayTracingInputs MakeRayTracingInputs(const RenderScene& scene, RGBuffer tlas, const LightingResources& lighting,
                                              RGTexture depth, const GBufferTargets& gbuffer) const;

        // Everything ray tracing needs; only created when the GPU supports DXR 1.1.
        struct RayTracingPasses
        {
            RayTracingPasses(GraphicsDevice& device, const ShaderCompiler& compiler);

            RayTracingScene scene;
            RayTracedShadows shadows;
            RayTracedAmbientOcclusion ambientOcclusion;
            RayTracedReflections reflections;
            PathTracer pathTracer;
            DdgiVolume ddgi;
        };

        // Which ray-traced effects run this frame (all false without ray tracing).
        struct RayTracingFeatures
        {
            bool shadows = false;
            bool ambientOcclusion = false;
            bool reflections = false;
            bool pathTracing = false;
            bool instancesView = false;
            bool globalIllumination = false;

            bool Any() const
            {
                return shadows || ambientOcclusion || reflections || pathTracing || instancesView || globalIllumination;
            }
        };

        RayTracingFeatures GetRayTracingFeatures(const RenderSettings& settings) const;

        GpuScene gpuScene_;
        LightSetup lightSetup_;
        FrameStructuredBuffer<ViewData> viewBuffer_;
        FrameStructuredBuffer<LightGpuData> lightBuffer_;
        SkyLight skyLight_;
        ReflectionProbes reflectionProbes_;

        ShadowPass shadowPass_;
        DepthPrepass depthPrepass_;
        GBufferPass gbufferPass_;
        LightClusteringPass lightClusteringPass_;
        DeferredLightingPass deferredLightingPass_;
        SkyPass skyPass_;
        TransparentPass transparentPass_;
        DepthPyramid depthPyramid_;
        AmbientOcclusion ambientOcclusion_;
        ScreenSpaceReflections screenSpaceReflections_;
        ScreenSpaceReflections screenSpaceGlobalIllumination_;
        RayTracingDenoiser ssgiDenoiser_;  // compute only: no ray tracing needed
        TemporalAA temporalAA_;
        AutoExposure autoExposure_;
        Bloom bloom_;
        TonemapPass tonemapPass_;
        EditorOverlayPass editorOverlayPass_;
        std::unique_ptr<RayTracingPasses> rayTracing_;

        DrawList cameraDrawList_;
        DrawList selectionDrawList_;
        std::vector<DrawList> shadowDrawLists_;
        LightingConstants lightingConstants_{};
        SceneRenderStats stats_;
        RayTracingFeatures rayTracingFeatures_;
        std::array<uint32_t, RayTracedShadowLights> rayTracedShadowLights_{};
        uint64_t pathTracingKey_ = 0;
        bool ddgiActive_ = false;
        float pixelSpread_ = 0.0f;

        // Reflection-probe capture of this frame (when capturingProbe_)
        bool capturingProbe_ = false;
        std::array<DrawList, 6> probeFaceDrawLists_;
        std::array<uint32_t, 6> probeFaceViewIndices_{};
        std::array<ViewConstants, 6> probeFaceConstants_{};
        LightingConstants probeLightingConstants_{};
        ViewConstants cameraConstants_{};  // rebound after the capture faces

        uint32_t renderWidth_ = 0;
        uint32_t renderHeight_ = 0;
        uint32_t outputWidth_ = 0;
        uint32_t outputHeight_ = 0;
        uint32_t overlayViewIndex_ = 0;  // the unjittered camera, so overlays do not shimmer
        uint32_t frameNumber_ = 0;

        // Temporal state
        bool temporalActive_ = false;
        bool resetHistory_ = true;
        std::optional<DirectX::XMFLOAT4X4> previousViewProjection_;
        DirectX::XMFLOAT3 previousCameraPosition_{};
        DirectX::XMFLOAT3 previousCameraForward_{};
        std::chrono::steady_clock::time_point lastFrameTime_{};
        float deltaSeconds_ = 0.0f;
    };
}
