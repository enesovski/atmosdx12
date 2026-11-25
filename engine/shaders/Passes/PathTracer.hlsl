#include "Lighting/GgxSampling.hlsli"
#include "Lighting/SurfaceLighting.hlsli"
#include "RayTracing/RayTracing.hlsli"
#include "Sky/SkyModel.hlsli"

// Reference path tracer (graphics/raytracing/PathTracer.cpp): one path per pixel per frame,
// accumulated into a float buffer until the camera, scene or settings change.
//   - unidirectional, up to maxBounces, Russian roulette after the third bounce
//   - next-event estimation for the sun (sampled in its disk) and one local light per bounce
//     (picked uniformly, sampled on its bulb), each with a visibility ray
//   - the raster path's GGX + Lambert BRDF, sampled as a mix of VNDF and cosine lobes; the
//     multiple-scattering compensation is off, because the extra bounces are traced for real
//   - the sky radiance function itself as the environment (no prefiltered cube), sun disk excluded
//     (the sun arrives through next-event estimation)
// CSInstances is the Ray Tracing Instances view: one primary ray per pixel, colored by draw.

// Mirrors PathTracerConstants in PathTracer.cpp.
struct PathTracerConstants
{
    RayTracingSceneIndices scene;
    uint accumulationUav;   // RGBA32F running sum
    uint outputUav;         // scene color
    uint sampleIndex;       // samples already in the sum
    uint maxBounces;
    float sunCosAngle;      // cosine of the sun's angular radius
    float sunDiskIntensity; // sun disk radiance scale for camera rays (matches the sky pass)
    float pixelSpread;      // radians per pixel
    uint accumulate;        // 0: show the sum without adding (the sample budget is reached)
};

ConstantBuffer<PathTracerConstants> Constants : register(b0);

float3 SkyRadiance(float3 direction)
{
    return GetSkyRadiance(direction, Lighting.sunDirection) * Lighting.ambientIntensity;
}

// Probability of sampling the specular lobe: its share of the expected reflectance.
float SpecularProbability(Surface surface)
{
    float NoV = saturate(dot(surface.normal, surface.view));
    float specular = Luminance(F_Schlick(surface.f0, NoV));
    float diffuse = Luminance(surface.diffuseColor) * (1.0 - specular);
    return clamp(specular / max(specular + diffuse, 1e-4), 0.1, 0.9);
}

float BsdfPdf(Surface surface, float3 light, float specularProbability)
{
    float alpha = surface.roughness * surface.roughness;
    float NoL = saturate(dot(surface.normal, light));
    return specularProbability * GetGgxReflectionPdf(surface.normal, surface.view, light, alpha) +
           (1.0 - specularProbability) * NoL / PI;
}

float3 SampleSun(RayTracingSceneIndices scene, Surface surface, float3 origin, inout RandomSequence random)
{
    if (Lighting.sunIntensity <= 0.0)
        return 0.0;

    float3 direction = SampleCone(Lighting.sunDirection, Constants.sunCosAngle, NextRandom2(random));

    if (dot(surface.normal, direction) <= 0.0)
        return 0.0;

    // Uniform in the disk's solid angle: radiance / pdf is the sun's illuminance.
    float visibility = TraceVisibility(scene, MakeRay(origin, direction, 1e4));
    return EvaluateBRDF(surface, direction) * Lighting.sunColor * Lighting.sunIntensity * visibility;
}

float3 SampleLocalLight(RayTracingSceneIndices scene, Surface surface, float3 origin, inout RandomSequence random)
{
    if (Lighting.lightCount == 0)
        return 0.0;

    uint lightIndex = min(uint(NextRandom(random) * Lighting.lightCount), Lighting.lightCount - 1);
    LightData light = LoadLight(lightIndex);

    float3 target = light.position + SampleSphere(NextRandom2(random)) * light.sourceRadius;
    float3 toLight = target - surface.position;
    float distanceSquared = dot(toLight, toLight);

    if (distanceSquared > light.range * light.range)
        return 0.0;

    float distance = sqrt(distanceSquared);
    float3 direction = toLight / distance;
    float attenuation = GetDistanceAttenuation(distanceSquared, light.range);

    if (light.type == LightTypeSpot)
        attenuation *= GetSpotAttenuation(light, direction);

    if (attenuation <= 0.0 || dot(surface.normal, direction) <= 0.0)
        return 0.0;

    float visibility = TraceVisibility(scene, MakeRay(origin, direction, max(distance - light.sourceRadius, 0.0)));
    return EvaluateBRDF(surface, direction) * light.color * attenuation * visibility * Lighting.lightCount;
}

float3 TracePath(uint2 pixel, inout RandomSequence random)
{
    RayTracingSceneIndices scene = Constants.scene;
    float2 uv = (pixel + NextRandom2(random)) * View.inverseViewportSize;
    float3 direction = GetViewDirection(uv);
    float3 origin = View.cameraPosition;

    float3 radiance = 0.0;
    float3 throughput = 1.0;
    float coneWidth = 0.0;
    float coneSpread = Constants.pixelSpread;

    for (uint bounce = 0; bounce <= Constants.maxBounces; ++bounce)
    {
        RayHit hit = TraceClosest(scene, MakeRay(origin, direction, 1e5));

        if (!hit.hit)
        {
            float3 sky = SkyRadiance(direction);

            if (bounce == 0)
                sky += GetSunDiskRadiance(direction, Lighting.sunDirection, Constants.sunDiskIntensity);

            radiance += throughput * sky;
            break;
        }

        coneWidth += coneSpread * hit.distance;
        HitSurface hitSurface = LoadHitSurface(scene, hit, direction, coneWidth);
        radiance += throughput * hitSurface.emissive;

        if (bounce == Constants.maxBounces)
            break;

        Surface surface = MakeSurfaceWithView(hitSurface.position, hitSurface.normal, -direction, hitSurface.baseColor,
                                              hitSurface.metallic, hitSurface.roughness, 1.0);
        surface.energyCompensation = 1.0;
        float3 shadingOrigin = OffsetRayOrigin(hitSurface.position, hitSurface.geometricNormal);

        radiance += throughput * (SampleSun(scene, surface, shadingOrigin, random) +
                                  SampleLocalLight(scene, surface, shadingOrigin, random));

        // Continue along a direction drawn from the BRDF.
        float specularProbability = SpecularProbability(surface);
        float alpha = surface.roughness * surface.roughness;
        float3 next = NextRandom(random) < specularProbability
                          ? SampleGgxReflection(surface.normal, surface.view, alpha, NextRandom2(random))
                          : SampleCosineHemisphere(surface.normal, NextRandom2(random));

        float pdf = BsdfPdf(surface, next, specularProbability);

        if (dot(next, surface.normal) <= 0.0 || dot(next, hitSurface.geometricNormal) <= 0.0 || pdf <= 1e-6)
            break;

        throughput *= EvaluateBRDF(surface, next) / pdf;

        if (bounce >= 3)
        {
            float survival = min(max(throughput.r, max(throughput.g, throughput.b)), 0.95);

            if (NextRandom(random) >= survival)
                break;

            throughput /= survival;
        }

        origin = shadingOrigin;
        direction = next;
        coneSpread += lerp(0.5, alpha, specularProbability);  // diffuse bounces blur texture lookups a lot
    }

    return radiance;
}

[numthreads(8, 8, 1)]
void CSPathTrace(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(View.viewportSize)))
        return;

    RWTexture2D<float4> accumulation = ResourceDescriptorHeap[Constants.accumulationUav];
    RWTexture2D<float4> output = ResourceDescriptorHeap[Constants.outputUav];
    float4 sum = Constants.sampleIndex == 0 ? 0.0 : accumulation[id.xy];

    if (Constants.accumulate)
    {
        RandomSequence random = MakeRandom(id.xy, Constants.sampleIndex, 7);
        float3 sample = TracePath(id.xy, random);

        if (any(isnan(sample)) || any(isinf(sample)))
            sample = 0.0;

        sum += float4(sample, 1.0);
        accumulation[id.xy] = sum;
    }

    output[id.xy] = float4(sum.rgb / max(sum.a, 1.0), 1.0);
}

[numthreads(8, 8, 1)]
void CSInstances(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(View.viewportSize)))
        return;

    RWTexture2D<float4> output = ResourceDescriptorHeap[Constants.outputUav];
    float3 direction = GetViewDirection((id.xy + 0.5) * View.inverseViewportSize);
    RayHit hit = TraceClosest(Constants.scene, MakeRay(View.cameraPosition, direction, 1e5));

    if (!hit.hit)
    {
        output[id.xy] = float4(0.02, 0.02, 0.03, 1.0);
        return;
    }

    HitSurface surface = LoadHitSurface(Constants.scene, hit, direction, Constants.pixelSpread * hit.distance);
    float shade = 0.35 + 0.65 * saturate(dot(surface.geometricNormal, -direction));
    output[id.xy] = float4(HashColor(hit.drawIndex) * shade, 1.0);
}
