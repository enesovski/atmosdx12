#pragma once

#include "graphics/rendergraph/RenderGraph.h"

#include <DirectXMath.h>

#include <cstddef>
#include <cstdint>

namespace atmos
{
    // Clustered light grid: screen tiles x logarithmic depth slices (shaders/Lighting/LightClusters.hlsli).
    namespace LightGrid
    {
        inline constexpr uint32_t TilesX = 16;
        inline constexpr uint32_t TilesY = 9;
        inline constexpr uint32_t Slices = 24;
        inline constexpr uint32_t ClusterCount = TilesX * TilesY * Slices;
        inline constexpr uint32_t MaxLightsPerCluster = 128;
        inline constexpr float NearDepth = 0.1f;
        inline constexpr float FarDepth = 500.0f;
    }

    inline constexpr uint32_t NoShadowView = UINT32_MAX;
    inline constexpr uint32_t NoResource = UINT32_MAX;  // an unbound bindless index in LightingConstants
    inline constexpr uint32_t RayTracedShadowLights = 3;  // local lights in the RT shadow mask (the sun is channel 0)

    // Bits of LightingConstants::flags; mirrored in shaders/Lighting/LightingCommon.hlsli.
    namespace LightingFlags
    {
        inline constexpr uint32_t SpecularOcclusion = 1u << 0;
        inline constexpr uint32_t ContactShadows = 1u << 1;
        inline constexpr uint32_t ProbeCapture = 1u << 2;  // all lights, cascades by bounds, sky-only ambient
    }

    // Mirrors LightData in shaders/Lighting/LightingCommon.hlsli.
    struct LightGpuData
    {
        DirectX::XMFLOAT3 position;
        float range;
        DirectX::XMFLOAT3 color;  // color * intensity
        uint32_t type;
        DirectX::XMFLOAT3 direction;
        float spotScale;
        float spotOffset;
        uint32_t shadowViewIndex;
        float sourceRadius;         // meters, for ray-traced soft shadows
        uint32_t rtShadowChannel;   // channel of the RT shadow mask (1-3), or NoShadowView
    };

    static_assert(sizeof(LightGpuData) == 64);

    // Mirrors LightingConstants in shaders/Lighting/LightingCommon.hlsli.
    struct LightingConstants
    {
        DirectX::XMFLOAT3 sunDirection;
        float sunIntensity;
        DirectX::XMFLOAT3 sunColor;
        uint32_t sunShadowsEnabled;

        uint32_t lightBufferIndex;
        uint32_t lightCount;
        uint32_t clusterLightCountsIndex;
        uint32_t clusterLightIndicesIndex;

        uint32_t clusterGridSize[3];
        uint32_t maxLightsPerCluster;

        DirectX::XMFLOAT2 clusterTileSize;
        float clusterDepthScale;
        float clusterDepthBias;

        uint32_t viewBufferIndex;
        uint32_t cascadeCount;
        uint32_t cascadeShadowMapIndex;
        uint32_t shadowAtlasIndex;

        DirectX::XMFLOAT4 cascadeSplits;

        DirectX::XMFLOAT2 cascadeTexelSize;
        DirectX::XMFLOAT2 atlasTexelSize;

        float shadowNormalOffset;
        uint32_t localShadowsEnabled;
        uint32_t imageBasedLightingEnabled;
        float ambientIntensity;

        uint32_t irradianceSHIndex;
        uint32_t specularCubeIndex;
        uint32_t brdfLutIndex;
        float specularMipCount;

        uint32_t debugView;
        uint32_t shadowFilter;
        float reflectionIntensity;
        uint32_t multiScatterEnabled;

        uint32_t ambientOcclusionIndex;  // half-resolution GTAO (bent normal, AO), or NoResource
        uint32_t reflectionIndex;        // SSR (radiance, confidence), or NoResource
        uint32_t probeBufferIndex;
        uint32_t probeCount;

        uint32_t probeCubeArrayIndex;
        uint32_t flags;                  // LightingFlags
        float contactShadowLength;
        uint32_t rtShadowMaskIndex;      // RT shadow mask (sun, 3 lights), or NoResource

        // DDGI probe volume (graphics/gi/DdgiVolume.h); ddgiEnabled is 0 without one.
        DirectX::XMFLOAT3 ddgiOrigin;    // position of probe (0, 0, 0)
        uint32_t ddgiEnabled;
        DirectX::XMFLOAT3 ddgiSpacing;   // meters between probes per axis
        uint32_t ddgiIrradianceIndex;
        uint32_t ddgiCounts[3];
        uint32_t ddgiDistanceIndex;
        uint32_t ddgiProbeDataIndex;
        float ddgiNormalBias;            // lookup offsets, in units of the smallest spacing
        float ddgiViewBias;
        float ddgiMaxDistance;           // meters a probe's distance map stores at most

        uint32_t ssgiIndex;              // SSGI (radiance, confidence), or NoResource
        uint32_t padding[3];
    };

    static_assert(sizeof(LightingConstants) == 288);
    static_assert(offsetof(LightingConstants, cascadeSplits) == 96);
    static_assert(offsetof(LightingConstants, irradianceSHIndex) == 144);

    // Sky-light outputs read by every lit pass.
    struct SkyLightResources
    {
        RGBuffer irradianceSH;
        RGTexture specularCube;
        RGTexture brdfLut;
        uint32_t specularMipCount = 1;
    };

    // Reflection-probe outputs read by every lit pass (graphics/lighting/ReflectionProbes.h).
    struct ReflectionProbeResources
    {
        RGTexture cubeArray;                    // GGX-prefiltered, SkyLight::SpecularMipCount mips
        uint32_t probeBufferIndex = NoResource; // ReflectionProbeGpuData (frame buffer), sorted smallest first
        uint32_t probeCount = 0;
    };

    // DDGI probe volume outputs (graphics/gi/DdgiVolume.h); invalid without a volume.
    struct DdgiResources
    {
        RGTexture irradiance;
        RGTexture distance;
        RGBuffer probeData;

        bool IsValid() const { return irradiance.IsValid(); }
    };

    // Graph resources a lit pass reads; invalid handles mean the feature is off this frame.
    struct LightingResources
    {
        RGTexture cascadeShadowMap;
        RGTexture shadowAtlas;
        RGBuffer clusterLightCounts;
        RGBuffer clusterLightIndices;
        SkyLightResources skyLight;
        ReflectionProbeResources reflectionProbes;
        DdgiResources ddgi;
    };

    // Declares the reads of every valid lighting resource for a lit pass.
    void DeclareLightingReads(RGBuilder& builder, const LightingResources& resources);

    // Completes the CPU-built constants with the bindless indices of this frame's resources.
    LightingConstants ResolveLightingConstants(const RGContext& context, const LightingResources& resources,
                                               LightingConstants constants);
}
