#ifndef ATMOS_LIGHTING_COMMON_HLSLI
#define ATMOS_LIGHTING_COMMON_HLSLI

#include "Common.hlsli"

// Mirrors LightingConstants in graphics/lighting/LightingTypes.h. Bound as the pass CBV (b2) by
// every pass that shades surfaces or builds the light grid.
struct LightingConstants
{
    float3 sunDirection;               // toward the sun
    float sunIntensity;
    float3 sunColor;
    uint sunShadowsEnabled;

    uint lightBufferIndex;
    uint lightCount;
    uint clusterLightCountsIndex;
    uint clusterLightIndicesIndex;

    uint3 clusterGridSize;
    uint maxLightsPerCluster;

    float2 clusterTileSize;            // pixels per cluster in x and y
    float clusterDepthScale;           // slice = log(viewDepth) * scale + bias
    float clusterDepthBias;

    uint viewBufferIndex;
    uint cascadeCount;
    uint cascadeShadowMapIndex;
    uint shadowAtlasIndex;

    float4 cascadeSplits;              // view depth where each cascade ends

    float2 cascadeTexelSize;
    float2 atlasTexelSize;

    float shadowNormalOffset;          // in shadow-map texels
    uint localShadowsEnabled;
    uint imageBasedLightingEnabled;
    float ambientIntensity;

    uint irradianceSHIndex;
    uint specularCubeIndex;
    uint brdfLutIndex;
    float specularMipCount;

    uint debugView;
    uint shadowFilter;
    float reflectionIntensity;
    uint multiScatterEnabled;

    uint ambientOcclusionIndex;        // half-resolution GTAO (bent normal, AO), or NoResource
    uint reflectionIndex;              // SSR (radiance, confidence), or NoResource
    uint probeBufferIndex;
    uint probeCount;

    uint probeCubeArrayIndex;
    uint flags;                        // LightingFlag*
    float contactShadowLength;
    uint padding;
};

ConstantBuffer<LightingConstants> Lighting : register(b2);

// Mirrors NoResource and LightingFlags in graphics/lighting/LightingTypes.h.
static const uint NoResource = 0xFFFFFFFF;
static const uint LightingFlagSpecularOcclusion = 1u << 0;
static const uint LightingFlagContactShadows = 1u << 1;
static const uint LightingFlagProbeCapture = 1u << 2;  // all lights, cascades by bounds, sky-only ambient

bool IsProbeCapture()
{
    return (Lighting.flags & LightingFlagProbeCapture) != 0;
}

// Mirrors LightGpuData in graphics/lighting/LightingTypes.h.
static const uint LightTypePoint = 0;
static const uint LightTypeSpot = 1;
static const uint NoShadow = 0xFFFFFFFF;

struct LightData
{
    float3 position;
    float range;
    float3 color;                      // color * intensity
    uint type;
    float3 direction;                  // spot axis
    float spotScale;
    float spotOffset;
    uint shadowViewIndex;              // first shadow view in the view buffer, or NoShadow
    uint2 padding;
};

// Mirrors DebugView in scene/RenderSettings.h.
static const uint DebugViewLit = 0;
static const uint DebugViewLightingOnly = 1;
static const uint DebugViewBaseColor = 2;
static const uint DebugViewNormals = 3;
static const uint DebugViewRoughness = 4;
static const uint DebugViewMetallic = 5;
static const uint DebugViewAmbientOcclusion = 6;
static const uint DebugViewShadowCascades = 7;
static const uint DebugViewLightComplexity = 8;
static const uint DebugViewMotionVectors = 9;
static const uint DebugViewExposure = 10;
static const uint DebugViewDirectLighting = 11;
static const uint DebugViewIndirectLighting = 12;
static const uint DebugViewReflections = 13;

// Mirrors ShadowFilter in scene/RenderSettings.h.
static const uint ShadowFilterHard = 0;
static const uint ShadowFilterPcf3x3 = 1;

// A lit surface point, independent of where its data came from (GBuffer or forward material).
struct Surface
{
    float3 position;
    float3 normal;
    float3 view;           // toward the eye
    float3 diffuseColor;   // base color * (1 - metallic)
    float3 f0;             // specular reflectance at normal incidence
    float roughness;
    float occlusion;
    float3 energyCompensation;  // multiplies specular: the energy single-scattering GGX loses
};

// Multiple-scattering compensation (Fdez-Aguera 2019, as in Filament): the split-sum LUT gives the
// single-scattering albedo E = A + B of a white specular lobe; the missing 1 - E is added back
// scaled by f0, which matters most for rough metals.
float3 GetEnergyCompensation(float3 f0, float NoV, float roughness)
{
    if (!Lighting.multiScatterEnabled)
        return 1.0;

    Texture2D<float2> brdfLut = ResourceDescriptorHeap[Lighting.brdfLutIndex];
    float2 scaleBias = brdfLut.SampleLevel(LinearClamp, float2(NoV, roughness), 0);
    return 1.0 + f0 * (1.0 / max(scaleBias.x + scaleBias.y, 1e-3) - 1.0);
}

Surface MakeSurface(float3 position, float3 normal, float3 baseColor, float metallic, float roughness, float occlusion)
{
    Surface surface;
    surface.position = position;
    surface.normal = normal;
    surface.view = normalize(View.cameraPosition - position);
    surface.diffuseColor = baseColor * (1.0 - metallic);
    surface.f0 = lerp(0.04, baseColor, metallic);
    surface.roughness = max(roughness, 0.045);
    surface.occlusion = occlusion;
    surface.energyCompensation = GetEnergyCompensation(surface.f0, saturate(dot(normal, surface.view)), surface.roughness);
    return surface;
}

LightData LoadLight(uint lightIndex)
{
    StructuredBuffer<LightData> lights = ResourceDescriptorHeap[Lighting.lightBufferIndex];
    return lights[lightIndex];
}

#endif
