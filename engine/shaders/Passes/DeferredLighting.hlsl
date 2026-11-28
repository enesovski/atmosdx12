#include "Lighting/SurfaceLighting.hlsli"
#include "Scene/GBuffer.hlsli"

// Lights every GBuffer pixel and adds into scene color (which holds emissive); sky pixels are
// skipped. Probe captures run it too, with LightingFlagProbeCapture and no screen-space inputs.

// Mirrors DeferredLightingConstants in DeferredLightingPass.cpp.
struct DeferredLightingConstants
{
    uint depthIndex;
    uint gbufferAIndex;
    uint gbufferBIndex;
    uint gbufferCIndex;
    uint velocityIndex;
    uint sceneColorUav;
};

ConstantBuffer<DeferredLightingConstants> Constants : register(b0);

float3 HeatMap(float t)
{
    t = saturate(t);
    return saturate(float3(t * 2.0 - 0.5, t < 0.5 ? t * 2.0 : 2.0 - t * 2.0, 1.0 - t * 2.0));
}

// Direction as hue, speed as brightness (saturating at 16 pixels per frame).
float3 VisualizeMotion(float2 velocityUv)
{
    float2 pixels = velocityUv * View.viewportSize;
    float hue = atan2(pixels.y, pixels.x) / (2.0 * PI) + 0.5;
    float3 rgb = saturate(abs(frac(hue + float3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0) - 1.0);
    return rgb * saturate(length(pixels) / 16.0);
}

// Upsamples half-resolution GTAO: the 2x2 nearest texels, bilinear weights times depth similarity
// so occlusion does not bleed across edges.
float4 UpsampleAmbientOcclusion(Texture2D<float> depthTexture, uint2 pixel, float linearDepth)
{
    Texture2D<float4> ambientOcclusion = ResourceDescriptorHeap[Lighting.ambientOcclusionIndex];
    uint2 halfSize;
    ambientOcclusion.GetDimensions(halfSize.x, halfSize.y);
    int2 fullMax = int2(View.viewportSize) - 1;

    // Ray-traced AO is already at full resolution.
    if (halfSize.x >= uint(View.viewportSize.x))
    {
        float4 value = ambientOcclusion[pixel];
        value.xyz = normalize(value.xyz + 1e-5);
        return value;
    }

    float2 position = pixel * 0.5;
    int2 base = int2(floor(position));
    float2 f = position - base;

    float4 sum = 0.0;
    float weightSum = 0.0;
    float4 nearest = float4(0.0, 0.0, 1.0, 1.0);
    float nearestDelta = 1e30;

    [unroll]
    for (uint i = 0; i < 4; ++i)
    {
        int2 offset = int2(i & 1, i >> 1);
        int2 texel = clamp(base + offset, 0, int2(halfSize) - 1);
        float4 value = ambientOcclusion[texel];
        float sampleDepth = GetLinearDepth(depthTexture[min(texel * 2, fullMax)]);
        float delta = abs(sampleDepth - linearDepth) / linearDepth;

        float2 bilinear = lerp(1.0 - f, f, float2(offset));
        float weight = bilinear.x * bilinear.y * exp2(-delta * 100.0);
        sum += value * weight;
        weightSum += weight;

        if (delta < nearestDelta)
        {
            nearestDelta = delta;
            nearest = value;
        }
    }

    float4 result = weightSum > 1e-4 ? sum / weightSum : nearest;
    result.xyz = normalize(result.xyz + 1e-5);
    return result;
}

// The face normal from the depth buffer: positions of the neighbours on the side whose depth is closer,
// so silhouettes do not mix two surfaces. Falls back to the shading normal where it cannot tell.
float3 ReconstructGeometricNormal(Texture2D<float> depthTexture, uint2 pixel, float3 position, float3 shadingNormal)
{
    int2 maxPixel = int2(View.viewportSize) - 1;
    float3 neighbours[4];
    float distances[4];
    static const int2 offsets[4] = { int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1) };

    [unroll]
    for (uint i = 0; i < 4; ++i)
    {
        int2 texel = clamp(int2(pixel) + offsets[i], 0, maxPixel);
        float depth = depthTexture[texel];
        neighbours[i] = ReconstructWorldPosition((texel + 0.5) * View.inverseViewportSize, depth);
        distances[i] = depth > 0.0 ? abs(GetLinearDepth(depth) - GetViewDepth(position)) : 1e30;
    }

    float3 dx = distances[0] < distances[1] ? neighbours[0] - position : position - neighbours[1];
    float3 dy = distances[2] < distances[3] ? neighbours[2] - position : position - neighbours[3];
    float3 normal = cross(dy, dx);
    float length2 = dot(normal, normal);

    if (length2 < 1e-12)
        return shadingNormal;

    normal *= rsqrt(length2);
    return dot(normal, shadingNormal) < 0.0 ? -normal : normal;
}

IndirectInputs LoadIndirectInputs(Surface surface, Texture2D<float> depthTexture, uint2 pixel, float linearDepth)
{
    IndirectInputs inputs = MakeIndirectInputs(surface);

    if (IsDdgiEnabled())
        inputs.geometricNormal = ReconstructGeometricNormal(depthTexture, pixel, surface.position, surface.normal);

    if (Lighting.ambientOcclusionIndex != NoResource)
    {
        float4 ambientOcclusion = UpsampleAmbientOcclusion(depthTexture, pixel, linearDepth);
        inputs.hasScreenSpaceAO = true;
        inputs.bentNormal = ambientOcclusion.xyz;
        inputs.ambientOcclusion = ambientOcclusion.w;

        // A bent normal facing away from the shading normal (thin geometry, normal maps) is not trustworthy.
        if (dot(inputs.bentNormal, surface.normal) < 0.0)
            inputs.bentNormal = surface.normal;
    }

    if (Lighting.ssgiIndex != NoResource)
    {
        Texture2D<float4> ssgi = ResourceDescriptorHeap[Lighting.ssgiIndex];
        float4 value = ssgi[pixel];
        inputs.ssgiRadiance = value.rgb;
        inputs.ssgiConfidence = saturate(value.a);
    }

    if (Lighting.reflectionIndex != NoResource)
    {
        Texture2D<float4> reflections = ResourceDescriptorHeap[Lighting.reflectionIndex];
        float4 reflection = reflections[pixel];
        inputs.ssrRadiance = reflection.rgb;
        inputs.ssrConfidence = saturate(reflection.a);
    }

    return inputs;
}

float3 GetDebugColor(GBufferData gbuffer, Surface surface, IndirectInputs inputs, float2 pixel, float viewDepth)
{
    switch (Lighting.debugView)
    {
        case DebugViewMotionVectors:
        {
            Texture2D<float2> velocity = ResourceDescriptorHeap[Constants.velocityIndex];
            return VisualizeMotion(velocity[uint2(pixel)]);
        }
        case DebugViewBaseColor:        return gbuffer.baseColor;
        case DebugViewNormals:          return gbuffer.normal * 0.5 + 0.5;
        case DebugViewRoughness:        return gbuffer.roughness;
        case DebugViewMetallic:         return gbuffer.metallic;
        case DebugViewAmbientOcclusion: return min(gbuffer.occlusion, inputs.ambientOcclusion);
        case DebugViewShadowCascades:
        {
            static const float3 cascadeColors[4] = { float3(1, 0.3, 0.3), float3(0.3, 1, 0.3), float3(0.3, 0.3, 1), float3(1, 1, 0.3) };
            float shadow = SampleSunShadow(surface.position, surface.normal, viewDepth);
            float3 tint = viewDepth <= Lighting.cascadeSplits[Lighting.cascadeCount - 1] ? cascadeColors[SelectCascade(viewDepth)] : 0.5;
            return tint * lerp(0.2, 1.0, shadow);
        }
        case DebugViewRayTracedShadows:
        {
            if (Lighting.rtShadowMaskIndex == NoResource)
                return 0.0;

            Texture2D<float4> mask = ResourceDescriptorHeap[Lighting.rtShadowMaskIndex];
            return mask[uint2(pixel)].x;  // sun visibility
        }
        case DebugViewLightComplexity:
        {
            uint clusterIndex = GetClusterIndex(GetClusterCoordinate(pixel, viewDepth));
            return HeatMap(GetClusterLightCount(clusterIndex) / 32.0);
        }
        default:
            return 0.0;
    }
}

// Views that are lit (so they go through exposure and the display transform) rather than raw values.
bool IsLitView(uint debugView)
{
    return debugView == DebugViewLit || debugView == DebugViewLightingOnly || debugView == DebugViewExposure ||
           debugView == DebugViewDirectLighting || debugView == DebugViewIndirectLighting ||
           debugView == DebugViewReflections || debugView == DebugViewGlobalIllumination;
}

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= (uint2)View.viewportSize))
        return;

    Texture2D<float> depthTexture = ResourceDescriptorHeap[Constants.depthIndex];
    float depth = depthTexture[id.xy];

    if (depth <= 0.0)
        return;

    Texture2D<float4> gbufferA = ResourceDescriptorHeap[Constants.gbufferAIndex];
    Texture2D<float4> gbufferB = ResourceDescriptorHeap[Constants.gbufferBIndex];
    Texture2D<float4> gbufferC = ResourceDescriptorHeap[Constants.gbufferCIndex];
    GBufferData gbuffer = DecodeGBuffer(gbufferA[id.xy], gbufferB[id.xy], gbufferC[id.xy]);

    float2 pixel = id.xy + 0.5;
    float3 worldPosition = ReconstructWorldPosition(pixel * View.inverseViewportSize, depth);
    float viewDepth = GetViewDepth(worldPosition);
    RWTexture2D<float4> sceneColor = ResourceDescriptorHeap[Constants.sceneColorUav];

    // Lighting Only: mid-grey dielectric albedo and no emissive.
    bool lightingOnly = Lighting.debugView == DebugViewLightingOnly;
    float3 baseColor = lightingOnly ? 0.5 : gbuffer.baseColor;
    float metallic = lightingOnly ? 0.0 : gbuffer.metallic;
    Surface surface = MakeSurface(worldPosition, gbuffer.normal, baseColor, metallic, gbuffer.roughness, gbuffer.occlusion);
    IndirectInputs inputs = LoadIndirectInputs(surface, depthTexture, id.xy, GetLinearDepth(depth));

    if (!IsLitView(Lighting.debugView))
    {
        sceneColor[id.xy] = float4(GetDebugColor(gbuffer, surface, inputs, pixel, viewDepth), 1.0);
        return;
    }

    if (gbuffer.shadingModel == ShadingModelUnlit)
        return;

    ContactShadowInputs contact = NoContactShadows();

    if (Lighting.flags & LightingFlagContactShadows)
    {
        contact.enabled = true;
        contact.depthIndex = Constants.depthIndex;
        contact.noise = InterleavedGradientNoise(pixel, View.frameNumber);
        contact.length = Lighting.contactShadowLength;
    }

    float3 direct = EvaluateDirectLighting(surface, pixel, viewDepth, contact);
    IndirectLighting indirect = EvaluateIndirectLighting(surface, inputs);

    switch (Lighting.debugView)
    {
        case DebugViewLightingOnly:     sceneColor[id.xy] = float4(direct + indirect.diffuse + indirect.specular, 1.0); return;
        case DebugViewDirectLighting:   sceneColor[id.xy] = float4(direct, 1.0); return;
        case DebugViewIndirectLighting: sceneColor[id.xy] = float4(indirect.diffuse + indirect.specular, 1.0); return;
        case DebugViewReflections:      sceneColor[id.xy] = float4(indirect.reflectedRadiance, 1.0); return;
        case DebugViewGlobalIllumination: sceneColor[id.xy] = float4(indirect.irradiance, 1.0); return;
        default:                        break;
    }

    sceneColor[id.xy] += float4(direct + indirect.diffuse + indirect.specular, 0.0);
}
