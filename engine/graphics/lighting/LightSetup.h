#pragma once

#include "graphics/Frustum.h"
#include "graphics/ShaderInterop.h"
#include "graphics/lighting/LightingTypes.h"

#include <array>
#include <cstdint>
#include <vector>

namespace atmos
{
    struct RenderScene;
    struct RenderView;

    // One shadow-map render: a cascade slice or an atlas tile.
    struct ShadowView
    {
        uint32_t viewIndex;   // into LightSetup::GetViews()
        Frustum frustum;
        bool isCascade;
        uint32_t cascade;     // slice in the cascade array
        uint32_t tileX;       // atlas pixel offset
        uint32_t tileY;
    };

    // Per-frame lights and shadows: GPU lights, stable sun cascades, and atlas tiles for the nearest
    // shadowed local lights. Views: camera, cascades, then tiles (6 per point, 1 per spot light).
    class LightSetup
    {
    public:
        static constexpr uint32_t CascadeCount = 4;
        static constexpr uint32_t MinCascadeResolution = 512;
        static constexpr uint32_t MaxCascadeResolution = 4096;
        static constexpr uint32_t AtlasResolution = 4096;
        static constexpr uint32_t AtlasTileSize = 512;
        static constexpr uint32_t MaxExtraViews = 1 + 6;  // the unjittered camera and six probe-capture faces
        static constexpr uint32_t MaxViews =
            1 + CascadeCount + (AtlasResolution / AtlasTileSize) * (AtlasResolution / AtlasTileSize) + MaxExtraViews;
        static constexpr uint32_t MaxLights = 1024;

        void Prepare(const RenderScene& scene, const RenderView& view);

        const std::vector<LightGpuData>& GetLights() const { return lights_; }
        const std::vector<ViewData>& GetViews() const { return views_; }
        const std::vector<ShadowView>& GetShadowViews() const { return shadowViews_; }
        bool HasSunShadows() const { return cascadeCount_ > 0; }
        bool HasLocalShadows() const { return localShadowCount_ > 0; }
        uint32_t GetCascadeResolution() const { return cascadeResolution_; }

        // Appends a camera view after the shadow views (the unjittered camera, probe-capture faces); returns its index.
        uint32_t AddCameraView(const DirectX::XMFLOAT4X4& viewProjection, const DirectX::XMFLOAT3& position);

        // Gives the shadow casters nearest `eye` the local-light channels of the ray-traced shadow mask
        // (1..RayTracedShadowLights) and returns their light indices (NoShadowView where unused).
        std::array<uint32_t, RayTracedShadowLights> AssignRayTracedShadows(const RenderScene& scene,
                                                                          const DirectX::XMFLOAT3& eye);

        // Sun, cascade and grid parameters. Bindless indices are filled in by the caller.
        LightingConstants BuildConstants(const RenderScene& scene, uint32_t width, uint32_t height) const;

    private:
        void SetupSun(const RenderScene& scene, const RenderView& view);
        void SetupLocalLights(const RenderScene& scene, const RenderView& view);

        std::vector<LightGpuData> lights_;
        std::vector<ViewData> views_;
        std::vector<ShadowView> shadowViews_;
        DirectX::XMFLOAT4 cascadeSplits_{};
        uint32_t cascadeCount_ = 0;
        uint32_t localShadowCount_ = 0;
        uint32_t cascadeResolution_ = 2048;
        DirectX::XMFLOAT3 sunDirection_{};
        DirectX::XMFLOAT3 sunColor_{};
        float sunIntensity_ = 0.0f;
    };
}
