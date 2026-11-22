#include "graphics/SceneRenderer.h"
#include "graphics/Frustum.h"
#include "graphics/RenderScene.h"
#include "graphics/RenderView.h"
#include "graphics/d3d12/CommandContext.h"
#include "graphics/d3d12/GraphicsConfig.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <type_traits>

using namespace DirectX;

namespace atmos
{
    namespace
    {
        constexpr uint32_t JitterSampleCount = 8;     // Halton(2, 3) sequence length, as in Unreal
        constexpr float CameraCutDistance = 2.0f;     // meters moved in one frame
        constexpr float CameraCutCosAngle = 0.866f;   // 30 degrees turned in one frame
        constexpr float MaxDeltaSeconds = 0.25f;

        float Halton(uint32_t index, uint32_t base)
        {
            float fraction = 1.0f;
            float result = 0.0f;

            for (; index > 0; index /= base)
            {
                fraction /= static_cast<float>(base);
                result += fraction * static_cast<float>(index % base);
            }

            return result;
        }

        // Debug views that show raw buffer values skip jitter, TAA and the display transform.
        bool ShowsRawValues(DebugView view)
        {
            return view != DebugView::Lit && view != DebugView::LightingOnly && view != DebugView::Exposure &&
                   view != DebugView::DirectLighting && view != DebugView::IndirectLighting &&
                   view != DebugView::Reflections;
        }

        // Views whose scene color is a full lit image, worth reflecting in later frames.
        bool ShowsLitImage(DebugView view)
        {
            return view == DebugView::Lit || view == DebugView::LightingOnly || view == DebugView::Exposure;
        }

        // FNV-1a over plain values, for change detection.
        class Hasher
        {
        public:
            void Add(uint32_t value) { AddBytes(&value, sizeof(value)); }
            void Add(uint64_t value) { AddBytes(&value, sizeof(value)); }
            void Add(float value) { AddBytes(&value, sizeof(value)); }
            void Add(bool value) { Add(static_cast<uint32_t>(value)); }
            void Add(const XMFLOAT3& value) { Add(value.x); Add(value.y); Add(value.z); }

            uint64_t Get() const { return hash_; }

        private:
            void AddBytes(const void* data, size_t size)
            {
                const auto* bytes = static_cast<const unsigned char*>(data);

                for (size_t i = 0; i < size; ++i)
                    hash_ = (hash_ ^ bytes[i]) * 0x100000001B3ull;
            }

            uint64_t hash_ = 0xCBF29CE484222325ull;
        };

        // Everything a reflection-probe capture sees, apart from the probe's own position.
        uint64_t ComputeProbeSceneKey(const RenderScene& scene)
        {
            Hasher hasher;
            hasher.Add(scene.sky.sunAzimuthDegrees);
            hasher.Add(scene.sky.sunElevationDegrees);
            hasher.Add(scene.sky.sunIntensity);
            hasher.Add(scene.assetRevision);

            const RenderSettings& settings = scene.settings;
            hasher.Add(settings.sunShadows);
            hasher.Add(settings.shadowDistance);
            hasher.Add(settings.cascadeSplitLambda);
            hasher.Add(settings.localShadows);
            hasher.Add(settings.maxShadowedLights);
            hasher.Add(settings.imageBasedLighting);
            hasher.Add(settings.ambientIntensity);
            hasher.Add(settings.reflectionIntensity);
            hasher.Add(settings.multiScatterSpecular);

            for (const RenderLight& light : scene.lights)
            {
                hasher.Add(static_cast<uint32_t>(light.type));
                hasher.Add(light.position);
                hasher.Add(light.direction);
                hasher.Add(light.color);
                hasher.Add(light.intensity);
                hasher.Add(light.range);
                hasher.Add(light.innerConeDegrees);
                hasher.Add(light.outerConeDegrees);
                hasher.Add(light.castsShadows);
            }

            for (const MeshInstance& instance : scene.meshInstances)
            {
                hasher.Add(static_cast<uint64_t>(std::bit_cast<uintptr_t>(instance.mesh)));

                for (int row = 0; row < 4; ++row)
                {
                    for (int column = 0; column < 4; ++column)
                        hasher.Add(instance.world.m[row][column]);
                }
            }

            return hasher.Get();
        }

        ViewConstants MakeViewConstants(const RenderView& view, const XMFLOAT4X4& projection,
                                        const XMFLOAT4X4& unjitteredViewProjection,
                                        const XMFLOAT4X4& previousViewProjection, uint32_t width, uint32_t height,
                                        uint32_t frameNumber)
        {
            const XMMATRIX viewProjection = XMLoadFloat4x4(&view.viewMatrix) * XMLoadFloat4x4(&projection);

            ViewConstants constants{};
            constants.view = view.viewMatrix;
            constants.projection = projection;
            XMStoreFloat4x4(&constants.viewProjection, viewProjection);
            XMStoreFloat4x4(&constants.inverseViewProjection, XMMatrixInverse(nullptr, viewProjection));
            constants.unjitteredViewProjection = unjitteredViewProjection;
            constants.previousViewProjection = previousViewProjection;
            constants.cameraPosition = view.position;
            constants.frameNumber = frameNumber;
            constants.viewportSize = { static_cast<float>(width), static_cast<float>(height) };
            constants.inverseViewportSize = { 1.0f / width, 1.0f / height };
            return constants;
        }

        bool UsesTemporalAA(const RenderSettings& settings)
        {
            return settings.antiAliasing == AntiAliasing::Temporal && !ShowsRawValues(settings.debugView);
        }
    }

    SceneRenderer::SceneRenderer(GraphicsDevice& device, const ShaderCompiler& compiler)
        : gpuScene_(device),
          viewBuffer_(device, LightSetup::MaxViews, L"View Data"),
          lightBuffer_(device, LightSetup::MaxLights, L"Light Data"),
          skyLight_(device, compiler),
          reflectionProbes_(device, compiler),
          shadowPass_(device, compiler),
          depthPrepass_(device, compiler),
          gbufferPass_(device, compiler),
          lightClusteringPass_(device, compiler),
          deferredLightingPass_(device, compiler),
          skyPass_(device, compiler),
          transparentPass_(device, compiler),
          depthPyramid_(device, compiler),
          ambientOcclusion_(device, compiler),
          screenSpaceReflections_(device, compiler),
          temporalAA_(device, compiler),
          autoExposure_(device, compiler),
          bloom_(device, compiler),
          tonemapPass_(device, compiler, GraphicsConfig::BackBufferFormat),
          editorOverlayPass_(device, compiler, GraphicsConfig::BackBufferFormat)
    {
    }

    ViewConstants SceneRenderer::Prepare(uint32_t frameIndex, const RenderScene& scene, const RenderView& view,
                                         uint32_t renderWidth, uint32_t renderHeight, uint32_t outputWidth,
                                         uint32_t outputHeight)
    {
        renderWidth_ = renderWidth;
        renderHeight_ = renderHeight;
        outputWidth_ = outputWidth;
        outputHeight_ = outputHeight;

        const auto now = std::chrono::steady_clock::now();
        deltaSeconds_ = frameNumber_ == 0 ? 0.0f
                                          : std::min(std::chrono::duration<float>(now - lastFrameTime_).count(), MaxDeltaSeconds);
        lastFrameTime_ = now;

        // History is meaningless after a cut, before the first frame, or when TAA just switched on.
        const bool temporal = UsesTemporalAA(scene.settings);
        resetHistory_ = !previousViewProjection_ || IsCameraCut(view) || temporal != temporalActive_;
        temporalActive_ = temporal;

        // Sub-pixel jitter (render pixels) moves the projection, so every frame samples new positions.
        XMFLOAT2 jitter{ 0.0f, 0.0f };

        if (temporal)
        {
            const uint32_t sample = frameNumber_ % JitterSampleCount + 1;
            jitter = { Halton(sample, 2) - 0.5f, Halton(sample, 3) - 0.5f };
        }

        RenderView jitteredView = view;
        jitteredView.projectionMatrix._31 += 2.0f * jitter.x / static_cast<float>(renderWidth);
        jitteredView.projectionMatrix._32 -= 2.0f * jitter.y / static_cast<float>(renderHeight);

        const XMMATRIX viewMatrix = XMLoadFloat4x4(&view.viewMatrix);
        const XMMATRIX unjitteredViewProjection = viewMatrix * XMLoadFloat4x4(&view.projectionMatrix);

        gpuScene_.Update(frameIndex, scene, resetHistory_);
        lightSetup_.Prepare(scene, jitteredView);

        XMFLOAT4X4 unjittered;
        XMStoreFloat4x4(&unjittered, unjitteredViewProjection);
        overlayViewIndex_ = lightSetup_.AddCameraView(unjittered, view.position);

        // At most one reflection probe captures per frame; its faces become extra views.
        const std::optional<XMFLOAT3> probeCapture =
            reflectionProbes_.Prepare(frameIndex, scene, view.position, ComputeProbeSceneKey(scene));
        capturingProbe_ = probeCapture.has_value();

        if (capturingProbe_)
            PrepareProbeCapture(*probeCapture);

        viewBuffer_.Write(frameIndex, lightSetup_.GetViews());
        lightBuffer_.Write(frameIndex, lightSetup_.GetLights());

        const Frustum cameraFrustum = Frustum::FromViewProjection(unjitteredViewProjection);
        gpuScene_.Cull(cameraFrustum, cameraDrawList_, true);
        gpuScene_.SortTransparentBackToFront(cameraDrawList_, view.position);
        gpuScene_.CullEntities(cameraFrustum, scene.overlays.selectedEntities, selectionDrawList_);

        const std::vector<ShadowView>& shadowViews = lightSetup_.GetShadowViews();
        shadowDrawLists_.resize(shadowViews.size());
        stats_.shadowDraws = 0;

        for (size_t i = 0; i < shadowViews.size(); ++i)
        {
            gpuScene_.Cull(shadowViews[i].frustum, shadowDrawLists_[i], false);
            stats_.shadowDraws += shadowDrawLists_[i].GetDrawCount();
        }

        lightingConstants_ = lightSetup_.BuildConstants(scene, renderWidth, renderHeight);
        lightingConstants_.viewBufferIndex = viewBuffer_.GetSrvIndex(frameIndex);
        lightingConstants_.lightBufferIndex = lightBuffer_.GetSrvIndex(frameIndex);

        // Captures: every light (no camera grid), cascades by bounds, sky-only ambient, the plain lit image.
        probeLightingConstants_ = lightingConstants_;
        probeLightingConstants_.flags = LightingFlags::ProbeCapture;
        probeLightingConstants_.debugView = static_cast<uint32_t>(DebugView::Lit);

        stats_.scene = gpuScene_.GetStats();
        stats_.visibleDraws = cameraDrawList_.GetDrawCount();
        stats_.lights = static_cast<uint32_t>(lightSetup_.GetLights().size());
        stats_.shadowViews = static_cast<uint32_t>(shadowViews.size());
        stats_.shadowedLights = 0;

        for (const LightGpuData& light : lightSetup_.GetLights())
            stats_.shadowedLights += light.shadowViewIndex != NoShadowView;

        stats_.reflectionProbes = reflectionProbes_.GetProbeCount();
        stats_.reflectionProbesPending = reflectionProbes_.GetPendingCount();

        ViewConstants constants = MakeViewConstants(jitteredView, jitteredView.projectionMatrix, unjittered,
                                                    resetHistory_ ? unjittered : *previousViewProjection_, renderWidth,
                                                    renderHeight, frameNumber_);
        constants.jitter = jitter;

        // Sharper mips while TAA (or upsampling) reconstructs detail (FSR's guidance: log2(ratio) - 1).
        constants.textureMipBias = std::log2(static_cast<float>(renderWidth) / outputWidth) + (temporal ? -1.0f : 0.0f);
        constants.flags = scene.settings.specularAntiAliasing ? ViewFlags::SpecularAntiAliasing : 0u;
        cameraConstants_ = constants;

        for (ViewConstants& face : probeFaceConstants_)
            face.flags = constants.flags;

        previousViewProjection_ = unjittered;
        previousCameraPosition_ = view.position;
        previousCameraForward_ = { view.viewMatrix._13, view.viewMatrix._23, view.viewMatrix._33 };
        ++frameNumber_;
        return constants;
    }

    void SceneRenderer::PrepareProbeCapture(const XMFLOAT3& capturePosition)
    {
        constexpr uint32_t size = ReflectionProbes::Size;

        for (uint32_t face = 0; face < 6; ++face)
        {
            const RenderView faceView = ReflectionProbes::GetFaceView(capturePosition, face);
            const XMMATRIX viewProjection = XMLoadFloat4x4(&faceView.viewMatrix) * XMLoadFloat4x4(&faceView.projectionMatrix);

            XMFLOAT4X4 faceViewProjection;
            XMStoreFloat4x4(&faceViewProjection, viewProjection);
            probeFaceViewIndices_[face] = lightSetup_.AddCameraView(faceViewProjection, capturePosition);
            probeFaceConstants_[face] = MakeViewConstants(faceView, faceView.projectionMatrix, faceViewProjection,
                                                          faceViewProjection, size, size, frameNumber_);
            gpuScene_.Cull(Frustum::FromViewProjection(viewProjection), probeFaceDrawLists_[face], false);
        }
    }

    // Renders the six faces with the camera's own passes at 128x128, each between a pass that binds
    // the face's ViewConstants and, after the last face, one that rebinds the camera's. The graph runs
    // passes in declaration order, so the binds bracket exactly the face passes.
    void SceneRenderer::AddProbeCapture(RenderGraph& graph, const RenderScene& scene, const LightingResources& lighting,
                                        RGTexture probeCubes)
    {
        constexpr uint32_t size = ReflectionProbes::Size;
        constexpr const wchar_t* faceNames[6] = { L"+X", L"-X", L"+Y", L"-Y", L"+Z", L"-Z" };
        const uint32_t viewBufferIndex = lightingConstants_.viewBufferIndex;

        auto bindView = [&graph](std::wstring name, const ViewConstants& constants) {
            graph.AddPass(std::move(name),
                [](RGBuilder& builder) { builder.SetSideEffects(); },
                [constants](RGContext& context) {
                    context.commands.SetGlobalConstantBuffer(RootSlot::ViewConstants, constants);
                });
        };

        for (uint32_t face = 0; face < 6; ++face)
        {
            bindView(std::format(L"Probe View {}", faceNames[face]), probeFaceConstants_[face]);

            const RGTexture depth = graph.CreateTexture(
                { .width = size, .height = size, .format = GraphicsConfig::DepthFormat, .debugName = L"Probe Depth" });
            const RGTexture color = graph.CreateTexture(
                { .width = size, .height = size, .format = GraphicsConfig::HdrColorFormat, .debugName = L"Probe Color" });

            depthPrepass_.AddToGraph(graph, gpuScene_, probeFaceDrawLists_[face], viewBufferIndex, depth,
                                     probeFaceViewIndices_[face], L"Probe Depth");
            const GBufferTargets gbuffer = gbufferPass_.AddToGraph(graph, gpuScene_, probeFaceDrawLists_[face], viewBufferIndex,
                                                                   depth, color, size, size, probeFaceViewIndices_[face],
                                                                   L"Probe GBuffer");
            deferredLightingPass_.AddToGraph(graph, probeLightingConstants_, lighting, depth, gbuffer, color, size, size, {},
                                             L"Probe Lighting");
            skyPass_.AddToGraph(graph, scene.sky, depth, color, false, L"Probe Sky");
            reflectionProbes_.AddFaceCopy(graph, color, face);
        }

        bindView(L"Probe View Restore", cameraConstants_);
        reflectionProbes_.AddFiltering(graph, probeCubes);
    }

    bool SceneRenderer::IsCameraCut(const RenderView& view) const
    {
        const XMVECTOR moved = XMLoadFloat3(&view.position) - XMLoadFloat3(&previousCameraPosition_);
        const XMFLOAT3 forward{ view.viewMatrix._13, view.viewMatrix._23, view.viewMatrix._33 };
        const float turned = XMVectorGetX(XMVector3Dot(XMLoadFloat3(&forward), XMLoadFloat3(&previousCameraForward_)));
        return XMVectorGetX(XMVector3Length(moved)) > CameraCutDistance || turned < CameraCutCosAngle;
    }

    void SceneRenderer::AddPasses(RenderGraph& graph, const RenderScene& scene, RGTexture output,
                                  const PostTonemapHook& postTonemap)
    {
        const uint32_t viewBufferIndex = lightingConstants_.viewBufferIndex;

        const RGTexture depth = graph.CreateTexture({
            .width = renderWidth_,
            .height = renderHeight_,
            .format = GraphicsConfig::DepthFormat,
            .debugName = L"Scene Depth",
        });

        const RGTexture sceneColor = graph.CreateTexture({
            .width = renderWidth_,
            .height = renderHeight_,
            .format = GraphicsConfig::HdrColorFormat,
            .debugName = L"Scene Color",
        });

        const RenderSettings& settings = scene.settings;

        LightingResources lighting;
        lighting.skyLight = skyLight_.AddToGraph(graph, scene.sky);

        shadowPass_.AddToGraph(graph, gpuScene_, lightSetup_.GetShadowViews(), shadowDrawLists_, viewBufferIndex,
                               lightSetup_.GetCascadeResolution(), lighting.cascadeShadowMap, lighting.shadowAtlas);

        // The light grid only needs the camera, so it is built before a probe capture rebinds the view.
        lightClusteringPass_.AddToGraph(graph, lightingConstants_, lighting);

        // Probe captures see the sky as ambient, never other probes.
        const ReflectionProbeResources probes = reflectionProbes_.AddToGraph(graph);

        if (capturingProbe_)
            AddProbeCapture(graph, scene, lighting, probes.cubeArray);

        lighting.reflectionProbes = probes;

        depthPrepass_.AddToGraph(graph, gpuScene_, cameraDrawList_, viewBufferIndex, depth);
        const GBufferTargets gbuffer = gbufferPass_.AddToGraph(graph, gpuScene_, cameraDrawList_, viewBufferIndex, depth,
                                                               sceneColor, renderWidth_, renderHeight_);

        // Screen-space lighting inputs; each is skipped (and costs nothing) when its setting is off.
        ScreenSpaceLighting screenSpace;

        if (settings.ambientOcclusion)
        {
            screenSpace.ambientOcclusion = ambientOcclusion_.AddToGraph(graph, depth, gbuffer.b, gbuffer.velocity, renderWidth_,
                                                                        renderHeight_, settings, frameNumber_, resetHistory_);
        }

        if (settings.screenSpaceReflections)
        {
            const DepthPyramidResult hiZ = depthPyramid_.AddToGraph(graph, depth, renderWidth_, renderHeight_);
            screenSpace.reflections = screenSpaceReflections_.AddToGraph(graph, depth, hiZ, gbuffer, renderWidth_, renderHeight_,
                                                                         settings, frameNumber_, resetHistory_);
        }

        deferredLightingPass_.AddToGraph(graph, lightingConstants_, lighting, depth, gbuffer, sceneColor, renderWidth_,
                                         renderHeight_, screenSpace);

        skyPass_.AddToGraph(graph, scene.sky, depth, sceneColor);
        transparentPass_.AddToGraph(graph, gpuScene_, cameraDrawList_, viewBufferIndex, lightingConstants_, lighting, depth,
                                    sceneColor);

        // The lit image feeds later frames' reflections; debug views keep the last lit copy.
        if (settings.screenSpaceReflections && ShowsLitImage(settings.debugView))
            screenSpaceReflections_.AddColorCopy(graph, sceneColor, cameraConstants_.unjitteredViewProjection);

        AddPostProcessing(graph, scene, sceneColor, depth, gbuffer.velocity, output, postTonemap);

        // Overlays are drawn at the output size; depth testing needs depth at that size too.
        const bool depthMatchesOutput = renderWidth_ == outputWidth_ && renderHeight_ == outputHeight_;
        editorOverlayPass_.AddToGraph(graph, gpuScene_, scene.overlays, cameraDrawList_, selectionDrawList_, viewBufferIndex,
                                      overlayViewIndex_, depthMatchesOutput ? depth : RGTexture{}, output, outputWidth_,
                                      outputHeight_);
    }

    void SceneRenderer::AddPostProcessing(RenderGraph& graph, const RenderScene& scene, RGTexture sceneColor,
                                          RGTexture depth, RGTexture velocity, RGTexture output,
                                          const PostTonemapHook& postTonemap)
    {
        const RenderSettings& settings = scene.settings;

        if (ShowsRawValues(settings.debugView))
        {
            tonemapPass_.AddToGraph(graph, { .hdr = sceneColor, .mode = TonemapMode::Passthrough }, settings,
                                    frameNumber_, output);
        }
        else
        {
            RGTexture hdr = sceneColor;
            uint32_t width = renderWidth_;
            uint32_t height = renderHeight_;

            if (temporalActive_)
            {
                hdr = temporalAA_.AddToGraph(graph, sceneColor, depth, velocity, outputWidth_, outputHeight_, resetHistory_);
                width = outputWidth_;
                height = outputHeight_;
            }

            const RGBuffer exposure = autoExposure_.AddToGraph(graph, hdr, width, height, settings, deltaSeconds_, false);
            const bool exposureView = settings.debugView == DebugView::Exposure;
            const BloomResult bloom = settings.bloom && !exposureView ? bloom_.AddToGraph(graph, hdr, width, height)
                                                                      : BloomResult{};

            tonemapPass_.AddToGraph(graph,
                                    { .hdr = hdr, .bloom = bloom.texture, .bloomLevels = bloom.levels, .exposure = exposure,
                                      .mode = exposureView ? TonemapMode::Exposure : TonemapMode::Display },
                                    settings, frameNumber_, output);
        }

        if (postTonemap)
            postTonemap(graph, output);
    }
}
