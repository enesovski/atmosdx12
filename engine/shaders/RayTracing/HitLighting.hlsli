#ifndef ATMOS_HIT_LIGHTING_HLSLI
#define ATMOS_HIT_LIGHTING_HLSLI

#include "Lighting/SurfaceLighting.hlsli"
#include "RayTracing/RayTracing.hlsli"

// Lighting at a ray hit, with the same BRDF and light code as the raster passes. Differences: the
// surface is seen from the ray, not the camera; the sun is shadowed by a visibility ray (cascades only
// cover the camera's view); every local light is tested (the cluster grid belongs to the camera) and
// keeps its shadow-map tile; ambient is probes and sky, as in probe captures.

Surface MakeHitLightingSurface(HitSurface hit, float3 rayDirection)
{
    return MakeSurfaceWithView(hit.position, hit.normal, -rayDirection, hit.baseColor, hit.metallic, hit.roughness,
                               hit.occlusion);
}

float3 EvaluateHitLighting(RayTracingSceneIndices scene, HitSurface hit, float3 rayDirection)
{
    Surface surface = MakeHitLightingSurface(hit, rayDirection);
    float3 origin = OffsetRayOrigin(hit.position, hit.geometricNormal);
    float3 color = hit.emissive;

    if (Lighting.sunIntensity > 0.0 && dot(surface.normal, Lighting.sunDirection) > 0.0)
    {
        float visibility = TraceVisibility(scene, MakeRay(origin, Lighting.sunDirection, 1e4));
        color += EvaluateBRDF(surface, Lighting.sunDirection) * Lighting.sunColor * Lighting.sunIntensity * visibility;
    }

    for (uint i = 0; i < Lighting.lightCount; ++i)
        color += EvaluateLocalLight(surface, LoadLight(i), NoContactShadows(), 0.0);

    IndirectInputs inputs = MakeIndirectInputs(surface);
    inputs.geometricNormal = hit.geometricNormal;
    IndirectLighting indirect = EvaluateIndirectLighting(surface, inputs);
    return color + indirect.diffuse + indirect.specular;
}

// What a ray that hits nothing sees: the sky's prefiltered radiance (no sun disk; the sun is a light).
float3 EvaluateMissRadiance(float3 direction)
{
    if (!Lighting.imageBasedLightingEnabled)
        return 0.0;

    TextureCube<float4> sky = ResourceDescriptorHeap[Lighting.specularCubeIndex];
    return Lighting.reflectionIntensity * sky.SampleLevel(LinearClamp, direction, 0).rgb;
}

#endif
