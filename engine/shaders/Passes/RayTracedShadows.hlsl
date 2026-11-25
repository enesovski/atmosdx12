#include "Lighting/GgxSampling.hlsli"
#include "Lighting/LightingCommon.hlsli"
#include "RayTracing/RayTracing.hlsli"
#include "Scene/GBuffer.hlsli"

// Ray-traced shadows (graphics/raytracing/RayTracedShadows.cpp): one visibility ray per pixel for the
// sun, toward a direction inside its disk, and one per traced local light, toward a point on its
// spherical bulb. Soft shadows come from those area sources; the denoiser averages the noise away.
// Output RGBA: sun, then the three traced local lights (1 = lit).

// Mirrors RtShadowConstants in RayTracedShadows.cpp.
struct RtShadowConstants
{
    RayTracingSceneIndices scene;
    uint depthIndex;
    uint normalIndex;       // GBuffer B
    uint outputUav;
    uint frameIndex;
    uint4 lightIndices;     // xyz: traced local lights (NoShadow if unused)
    float sunCosAngle;      // cosine of the sun's angular radius
};

ConstantBuffer<RtShadowConstants> Constants : register(b0);

[numthreads(8, 8, 1)]
void CSTrace(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(View.viewportSize)))
        return;

    RWTexture2D<float4> output = ResourceDescriptorHeap[Constants.outputUav];
    Texture2D<float> depthTexture = ResourceDescriptorHeap[Constants.depthIndex];
    float depth = depthTexture[id.xy];

    if (depth <= 0.0)
    {
        output[id.xy] = 1.0;
        return;
    }

    Texture2D<float4> normals = ResourceDescriptorHeap[Constants.normalIndex];
    float3 normal = DecodeOctahedral(normals[id.xy].xy);
    float3 position = ReconstructWorldPosition((id.xy + 0.5) * View.inverseViewportSize, depth);
    float3 origin = OffsetRayOrigin(position, normal) + normal * 0.002 * GetLinearDepth(depth);

    RandomSequence random = MakeRandom(id.xy, Constants.frameIndex, 0);
    float4 visibility = 1.0;

    if (Lighting.sunIntensity > 0.0 && dot(normal, Lighting.sunDirection) > 0.0)
    {
        float3 direction = SampleCone(Lighting.sunDirection, Constants.sunCosAngle, NextRandom2(random));
        visibility.x = dot(normal, direction) > 0.0 ? TraceVisibility(Constants.scene, MakeRay(origin, direction, 1e4)) : 0.0;
    }
    else
    {
        visibility.x = 0.0;
    }

    [unroll]
    for (uint i = 0; i < 3; ++i)
    {
        uint lightIndex = Constants.lightIndices[i];

        if (lightIndex == NoShadow)
            continue;

        LightData light = LoadLight(lightIndex);
        float3 target = light.position + SampleSphere(NextRandom2(random)) * light.sourceRadius;
        float3 toLight = target - origin;
        float distance = length(toLight);

        if (distance > light.range)
            continue;  // unlit anyway

        float3 direction = toLight / distance;
        visibility[i + 1] = dot(normal, direction) > 0.0
                                ? TraceVisibility(Constants.scene, MakeRay(origin, direction, max(distance - light.sourceRadius, 0.0)))
                                : 0.0;
    }

    output[id.xy] = visibility;
}
