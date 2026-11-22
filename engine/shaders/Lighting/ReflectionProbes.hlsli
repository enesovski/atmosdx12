#ifndef ATMOS_REFLECTION_PROBES_HLSLI
#define ATMOS_REFLECTION_PROBES_HLSLI

#include "Lighting/LightingCommon.hlsli"

// Specular environment lighting: box-projected reflection probes blended by influence, then the sky
// for whatever weight the probes leave (graphics/lighting/ReflectionProbes.h).

// Mirrors ReflectionProbeGpuData in graphics/lighting/ReflectionProbes.h.
struct ReflectionProbeData
{
    float3 position;       // capture point
    float intensity;
    float3 boxMin;         // influence and parallax box, world space
    float blendDistance;
    float3 boxMax;
    uint cubeIndex;        // cube in the probe array
};

// 1 deep inside the box, fading to 0 at its faces over the blend distance; 0 outside.
float GetProbeInfluence(ReflectionProbeData probe, float3 position)
{
    float3 inside = min(position - probe.boxMin, probe.boxMax - position);
    float distanceToFace = min(inside.x, min(inside.y, inside.z));
    return saturate(distanceToFace / max(probe.blendDistance, 1e-3));
}

// Parallax correction (Lagarde 2012): where the reflection ray leaves the box, seen from the capture point.
float3 BoxProjectDirection(ReflectionProbeData probe, float3 position, float3 direction)
{
    float3 safeDirection = select(abs(direction) < 1e-5, (float3)1e-5, direction);
    float3 exitDistances = max((probe.boxMax - position) / safeDirection, (probe.boxMin - position) / safeDirection);
    float exitDistance = min(exitDistances.x, min(exitDistances.y, exitDistances.z));
    return position + direction * exitDistance - probe.position;
}

// Prefiltered radiance around `reflection` for `roughness`. Probes are sorted smallest first, so a
// small probe inside a large one takes precedence; each passes on the weight it leaves.
float3 SampleSpecularEnvironment(float3 position, float3 reflection, float roughness)
{
    float mip = roughness * (Lighting.specularMipCount - 1.0);
    float remaining = 1.0;
    float3 color = 0.0;

    if (Lighting.probeCount > 0)
    {
        StructuredBuffer<ReflectionProbeData> probes = ResourceDescriptorHeap[Lighting.probeBufferIndex];
        TextureCubeArray<float4> cubes = ResourceDescriptorHeap[Lighting.probeCubeArrayIndex];

        for (uint i = 0; i < Lighting.probeCount && remaining > 1e-3; ++i)
        {
            ReflectionProbeData probe = probes[i];
            float weight = GetProbeInfluence(probe, position);

            if (weight <= 0.0)
                continue;

            float3 direction = BoxProjectDirection(probe, position, reflection);
            float3 radiance = cubes.SampleLevel(LinearClamp, float4(direction, probe.cubeIndex), mip).rgb;
            color += remaining * weight * probe.intensity * radiance;
            remaining *= 1.0 - weight;
        }
    }

    if (Lighting.imageBasedLightingEnabled && remaining > 0.0)
    {
        TextureCube<float4> sky = ResourceDescriptorHeap[Lighting.specularCubeIndex];
        color += remaining * Lighting.reflectionIntensity * sky.SampleLevel(LinearClamp, reflection, mip).rgb;
    }

    return color;
}

#endif
