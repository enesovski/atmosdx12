#include "Lighting/GgxSampling.hlsli"
#include "RayTracing/RayTracing.hlsli"
#include "Scene/GBuffer.hlsli"

// Ray-traced ambient occlusion (graphics/raytracing/RayTracedAmbientOcclusion.cpp): one
// cosine-distributed visibility ray per pixel, at full resolution, up to the AO radius. Occluders
// fade out over the outer 60% of the radius, as in GTAO, so both modes compare at the same setting.
// Output RGBA16F, the same layout as GTAO: world-space bent-normal sample (xyz), visibility (w).

// Mirrors RtaoConstants in RayTracedAmbientOcclusion.cpp.
struct RtaoConstants
{
    RayTracingSceneIndices scene;
    uint depthIndex;
    uint normalIndex;   // GBuffer B
    uint outputUav;
    uint frameIndex;
    float radius;
};

ConstantBuffer<RtaoConstants> Constants : register(b0);

static const float FalloffStart = 0.4;

[numthreads(8, 8, 1)]
void CSTrace(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(View.viewportSize)))
        return;

    RWTexture2D<float4> output = ResourceDescriptorHeap[Constants.outputUav];
    Texture2D<float> depthTexture = ResourceDescriptorHeap[Constants.depthIndex];
    float depth = depthTexture[id.xy];

    Texture2D<float4> normals = ResourceDescriptorHeap[Constants.normalIndex];
    float3 normal = DecodeOctahedral(normals[id.xy].xy);

    if (depth <= 0.0)
    {
        output[id.xy] = float4(normal, 1.0);
        return;
    }

    float3 position = ReconstructWorldPosition((id.xy + 0.5) * View.inverseViewportSize, depth);
    float3 origin = OffsetRayOrigin(position, normal) + normal * 0.002 * GetLinearDepth(depth);

    RandomSequence random = MakeRandom(id.xy, Constants.frameIndex, 1);
    float3 direction = SampleCosineHemisphere(normal, NextRandom2(random));

    RayHit hit = TraceClosest(Constants.scene, MakeRay(origin, direction, Constants.radius));
    float occlusion = hit.hit ? saturate((1.0 - hit.distance / Constants.radius) / (1.0 - FalloffStart)) : 0.0;
    float visibility = 1.0 - occlusion;

    // The bent normal is the average unoccluded direction; occluded samples contribute the normal
    // weakly, so a fully occluded pixel still averages to something sensible.
    output[id.xy] = float4(lerp(normal * 0.1, direction, visibility), visibility);
}
