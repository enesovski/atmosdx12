#include "Lighting/GgxSampling.hlsli"
#include "RayTracing/HitLighting.hlsli"
#include "Scene/GBuffer.hlsli"

// Ray-traced reflections (graphics/raytracing/RayTracedReflections.cpp). The trace mirrors the SSR
// trace: half resolution, a different pixel of each 2x2 quad every frame, one GGX VNDF ray per
// pixel. Each hit is shaded with the hit lighting library; misses see the sky. SSR's resolve (ray
// reuse) and temporal passes then filter the result, reading:
//   rays      RGBA32F  hit position (world), pdf (0 = no ray)
//   radiance  RGBA16F  radiance arriving along the ray

// Mirrors RtReflectionConstants in RayTracedReflections.cpp.
struct RtReflectionConstants
{
    RayTracingSceneIndices scene;
    uint depthIndex;
    uint normalIndex;     // GBuffer B
    uint materialIndex;   // GBuffer C
    uint raysUav;
    uint radianceUav;
    uint frameIndex;
    float maxRoughness;
    float pixelSpread;    // radians per pixel, for the ray cone
};

ConstantBuffer<RtReflectionConstants> Constants : register(b0);

static const float LobeTrim = 0.15;  // the same trim as SSR: drops the GGX tail
static const float MaxDistance = 1e4;

[numthreads(8, 8, 1)]
void CSTrace(uint3 id : SV_DispatchThreadID)
{
    uint2 halfSize = (uint2(View.viewportSize) + 1) / 2;

    if (any(id.xy >= halfSize))
        return;

    RWTexture2D<float4> rays = ResourceDescriptorHeap[Constants.raysUav];
    RWTexture2D<float4> radianceOutput = ResourceDescriptorHeap[Constants.radianceUav];

    static const uint2 quadOffsets[4] = { uint2(0, 0), uint2(1, 1), uint2(1, 0), uint2(0, 1) };
    uint2 pixel = min(id.xy * 2 + quadOffsets[Constants.frameIndex & 3], uint2(View.viewportSize) - 1);

    Texture2D<float> depthTexture = ResourceDescriptorHeap[Constants.depthIndex];
    Texture2D<float4> normals = ResourceDescriptorHeap[Constants.normalIndex];
    Texture2D<float4> materials = ResourceDescriptorHeap[Constants.materialIndex];
    float depth = depthTexture[pixel];
    float roughness = max(materials[pixel].g, MinRoughness);

    if (depth <= 0.0 || roughness > Constants.maxRoughness)
    {
        rays[id.xy] = 0.0;
        radianceOutput[id.xy] = 0.0;
        return;
    }

    float3 normal = DecodeOctahedral(normals[pixel].xy);
    float3 position = ReconstructWorldPosition((pixel + 0.5) * View.inverseViewportSize, depth);
    float3 view = normalize(View.cameraPosition - position);
    float alpha = roughness * roughness;

    // Never-repeating per-frame noise: a cyclic pattern would make the temporal filter pulse.
    RandomSequence random = MakeRandom(pixel, Constants.frameIndex, 2);
    float2 u = NextRandom2(random);
    u.x *= 1.0 - LobeTrim;
    float3 direction = SampleGgxReflection(normal, view, alpha, u);

    if (dot(direction, normal) <= 0.0)
    {
        rays[id.xy] = 0.0;
        radianceOutput[id.xy] = 0.0;
        return;
    }

    float pdf = GetGgxReflectionPdf(normal, view, direction, alpha);
    float3 origin = OffsetRayOrigin(position, normal) + normal * 0.002 * GetLinearDepth(depth);
    RayHit hit = TraceClosest(Constants.scene, MakeRay(origin, direction, MaxDistance));

    float3 radiance;
    float3 hitPosition;

    if (hit.hit)
    {
        // The cone starts at the pixel's footprint and widens with the lobe (roughness).
        float distanceToCamera = length(View.cameraPosition - position);
        float coneWidth = Constants.pixelSpread * distanceToCamera + (Constants.pixelSpread + alpha) * hit.distance;
        HitSurface surface = LoadHitSurface(Constants.scene, hit, direction, coneWidth);
        radiance = EvaluateHitLighting(Constants.scene, surface, direction);
        hitPosition = surface.position;
    }
    else
    {
        radiance = EvaluateMissRadiance(direction);
        hitPosition = origin + direction * MaxDistance;
    }

    rays[id.xy] = float4(hitPosition, pdf);
    radianceOutput[id.xy] = float4(max(radiance, 0.0), 1.0);
}
