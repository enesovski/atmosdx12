#include "graphics/SceneRenderer.h"
#include "graphics/Frustum.h"
#include "graphics/RenderScene.h"
#include "graphics/RenderView.h"
#include "graphics/d3d12/GraphicsConfig.h"

#include <algorithm>
#include <cmath>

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
            return view != DebugView::Lit && view != DebugView::LightingOnly && view != DebugView::Exposure;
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
          shadowPass_(device, compiler),
          depthPrepass_(device, compiler),
          gbufferPass_(device, compiler),
          lightClusteringPass_(device, compiler),
          deferredLightingPass_(device, compiler),
          skyPass_(device, compiler),
          transparentPass_(device, compiler),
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
        const XMMATRIX viewProjection = viewMatrix * XMLoadFloat4x4(&jitteredView.projectionMatrix);

        gpuScene_.Update(frameIndex, scene, resetHistory_);
        lightSetup_.Prepare(scene, jitteredView);

        XMFLOAT4X4 unjittered;
        XMStoreFloat4x4(&unjittered, unjitteredViewProjection);
        overlayViewIndex_ = lightSetup_.AddCameraView(unjittered, view.position);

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

        stats_.scene = gpuScene_.GetStats();
        stats_.visibleDraws = cameraDrawList_.GetDrawCount();
        stats_.lights = static_cast<uint32_t>(lightSetup_.GetLights().size());
        stats_.shadowViews = static_cast<uint32_t>(shadowViews.size());
        stats_.shadowedLights = 0;

        for (const LightGpuData& light : lightSetup_.GetLights())
            stats_.shadowedLights += light.shadowViewIndex != NoShadowView;

        ViewConstants constants{};
        constants.view = view.viewMatrix;
        constants.projection = jitteredView.projectionMatrix;
        XMStoreFloat4x4(&constants.viewProjection, viewProjection);
        XMStoreFloat4x4(&constants.inverseViewProjection, XMMatrixInverse(nullptr, viewProjection));
        constants.unjitteredViewProjection = unjittered;
        constants.previousViewProjection = resetHistory_ ? unjittered : *previousViewProjection_;
        constants.cameraPosition = view.position;
        constants.frameNumber = frameNumber_;
        constants.viewportSize = { static_cast<float>(renderWidth), static_cast<float>(renderHeight) };
        constants.inverseViewportSize = { 1.0f / renderWidth, 1.0f / renderHeight };
        constants.jitter = jitter;

        // Sharper mips while TAA (or upsampling) reconstructs detail (FSR's guidance: log2(ratio) - 1).
        constants.textureMipBias = std::log2(static_cast<float>(renderWidth) / outputWidth) + (temporal ? -1.0f : 0.0f);
        constants.flags = scene.settings.specularAntiAliasing ? ViewFlags::SpecularAntiAliasing : 0u;

        previousViewProjection_ = unjittered;
        previousCameraPosition_ = view.position;
        previousCameraForward_ = { view.viewMatrix._13, view.viewMatrix._23, view.viewMatrix._33 };
        ++frameNumber_;
        return constants;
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

        LightingResources lighting;
        lighting.skyLight = skyLight_.AddToGraph(graph, scene.sky);

        shadowPass_.AddToGraph(graph, gpuScene_, lightSetup_.GetShadowViews(), shadowDrawLists_, viewBufferIndex,
                               lightSetup_.GetCascadeResolution(), lighting.cascadeShadowMap, lighting.shadowAtlas);

        depthPrepass_.AddToGraph(graph, gpuScene_, cameraDrawList_, viewBufferIndex, depth);
        const GBufferTargets gbuffer = gbufferPass_.AddToGraph(graph, gpuScene_, cameraDrawList_, viewBufferIndex, depth,
                                                               sceneColor, renderWidth_, renderHeight_);

        lightClusteringPass_.AddToGraph(graph, lightingConstants_, lighting);
        deferredLightingPass_.AddToGraph(graph, lightingConstants_, lighting, depth, gbuffer, sceneColor, renderWidth_,
                                         renderHeight_);

        skyPass_.AddToGraph(graph, scene.sky, depth, sceneColor);
        transparentPass_.AddToGraph(graph, gpuScene_, cameraDrawList_, viewBufferIndex, lightingConstants_, lighting, depth,
                                    sceneColor);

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
