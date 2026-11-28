#ifndef ATMOS_DDGI_HLSLI
#define ATMOS_DDGI_HLSLI

#include "Lighting/LightingCommon.hlsli"

// Dynamic diffuse global illumination (Majercik et al. 2019), the probe volume of graphics/gi/DdgiVolume.h.
// A grid of probes; each stores, in octahedral maps:
//   irradiance  6x6 texels (+1 border), RGBA16F: cosine-weighted average radiance, i.e. irradiance / PI
//   distance    14x14 texels (+1 border), RG16F: mean and mean squared distance to the nearest surface
// Atlas layout: one Texture2DArray slice per probe z, probes tiled in x and y within the slice.
// Probe data (StructuredBuffer<float4>): xyz = relocation offset from the grid point, w = state.

static const uint DdgiIrradianceTexels = 6;
static const uint DdgiDistanceTexels = 14;
static const float DdgiProbeStateActive = 0.0;
static const float DdgiProbeStateInactive = 1.0;

bool IsDdgiEnabled()
{
    return Lighting.ddgiEnabled != 0;
}

// Octahedral mapping between unit directions and [-1, 1]^2 (Cigolle et al. 2014).
float2 DdgiOctEncode(float3 direction)
{
    float3 n = direction / (abs(direction.x) + abs(direction.y) + abs(direction.z));
    float2 signs = select(n.xy >= 0.0, (float2)1.0, (float2)-1.0);
    return n.z >= 0.0 ? n.xy : (1.0 - abs(n.yx)) * signs;
}

float3 DdgiOctDecode(float2 uv)
{
    float3 n = float3(uv, 1.0 - abs(uv.x) - abs(uv.y));
    float2 signs = select(n.xy >= 0.0, (float2)1.0, (float2)-1.0);

    if (n.z < 0.0)
        n.xy = (1.0 - abs(n.yx)) * signs;

    return normalize(n);
}

uint DdgiProbeCount()
{
    return Lighting.ddgiCounts.x * Lighting.ddgiCounts.y * Lighting.ddgiCounts.z;
}

uint3 DdgiProbeCoord(uint probeIndex)
{
    uint3 counts = Lighting.ddgiCounts;
    return uint3(probeIndex % counts.x, (probeIndex / counts.x) % counts.y, probeIndex / (counts.x * counts.y));
}

uint DdgiProbeIndex(uint3 coord)
{
    return coord.x + Lighting.ddgiCounts.x * (coord.y + Lighting.ddgiCounts.y * coord.z);
}

float4 LoadDdgiProbeData(uint probeIndex)
{
    StructuredBuffer<float4> data = ResourceDescriptorHeap[Lighting.ddgiProbeDataIndex];
    return data[probeIndex];
}

// World position of a probe, relocation included.
float3 DdgiProbePosition(uint3 coord, float3 offset)
{
    return Lighting.ddgiOrigin + float3(coord) * Lighting.ddgiSpacing + offset;
}

// Atlas uv (and slice) of a direction inside one probe's octahedral map.
float3 DdgiAtlasUv(uint3 coord, float3 direction, uint interiorTexels, float2 atlasSize)
{
    float2 base = float2(coord.xy) * (interiorTexels + 2) + 1.0;
    float2 texel = base + (DdgiOctEncode(direction) * 0.5 + 0.5) * interiorTexels;
    return float3(texel / atlasSize, coord.z);
}

float MinDdgiSpacing()
{
    return min(Lighting.ddgiSpacing.x, min(Lighting.ddgiSpacing.y, Lighting.ddgiSpacing.z));
}

// Irradiance / PI arriving at `position` around `normal`, from the eight surrounding probes. Each probe is
// weighted by trilinear position, by whether it lies in front of the surface (wrap shading), and by
// whether the surface is visible from it (Chebyshev test on the distance moments), so light does not
// leak through walls. `view` points toward the eye (or ray origin) and biases the lookup off the
// surface, which avoids self-shadowing from the probes' own depth.
// `normal` picks the irradiance direction and may carry normal-map detail; the bias and the facing
// weights use the smooth `geometricNormal`, because offsetting along a detailed normal moves the
// lookup point by centimetres between neighbouring pixels and makes the visibility test sparkle.
float3 SampleDdgiIrradiance(float3 position, float3 normal, float3 geometricNormal, float3 view)
{
    Texture2DArray<float4> irradianceAtlas = ResourceDescriptorHeap[Lighting.ddgiIrradianceIndex];
    Texture2DArray<float2> distanceAtlas = ResourceDescriptorHeap[Lighting.ddgiDistanceIndex];

    float3 irradianceSize, distanceSize;
    irradianceAtlas.GetDimensions(irradianceSize.x, irradianceSize.y, irradianceSize.z);
    distanceAtlas.GetDimensions(distanceSize.x, distanceSize.y, distanceSize.z);

    float spacing = MinDdgiSpacing();
    float3 biasedPosition = position + (geometricNormal * Lighting.ddgiNormalBias + view * Lighting.ddgiViewBias) * spacing;

    float3 gridPosition = (biasedPosition - Lighting.ddgiOrigin) / Lighting.ddgiSpacing;
    int3 maxCoord = int3(Lighting.ddgiCounts) - 1;
    int3 baseCoord = clamp(int3(floor(gridPosition)), 0, max(maxCoord - 1, 0));
    float3 alpha = saturate(gridPosition - float3(baseCoord));

    float3 sum = 0.0;
    float weightSum = 0.0;

    [unroll]
    for (uint i = 0; i < 8; ++i)
    {
        uint3 offset = uint3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
        uint3 coord = uint3(min(baseCoord + int3(offset), maxCoord));
        float4 probe = LoadDdgiProbeData(DdgiProbeIndex(coord));

        if (probe.w != DdgiProbeStateActive)
            continue;

        float3 probePosition = DdgiProbePosition(coord, probe.xyz);
        float3 toProbe = probePosition - position;
        float3 directionToProbe = normalize(toProbe + 1e-6);

        // Smooth backface test: probes behind the surface count less, but never zero (thin walls).
        float wrap = (dot(directionToProbe, geometricNormal) + 1.0) * 0.5;
        float weight = wrap * wrap + 0.2;

        // Chebyshev visibility: is the (biased) point closer than what the probe sees in its direction?
        float3 probeToPoint = biasedPosition - probePosition;
        float distanceToPoint = length(probeToPoint);
        float2 moments = distanceAtlas.SampleLevel(LinearClamp, DdgiAtlasUv(coord, probeToPoint / max(distanceToPoint, 1e-4),
                                                                           DdgiDistanceTexels, distanceSize.xy), 0);
        float chebyshev = 1.0;

        if (distanceToPoint > moments.x)
        {
            float variance = abs(moments.x * moments.x - moments.y);
            float delta = distanceToPoint - moments.x;
            chebyshev = variance / (variance + delta * delta);
            chebyshev = max(chebyshev * chebyshev * chebyshev, 0.0);
        }

        weight *= max(chebyshev, 0.05);

        // Crush tiny weights, so far-away probes do not tint the result.
        const float crush = 0.2;
        if (weight < crush)
            weight *= weight * weight / (crush * crush);

        float3 trilinear = lerp(1.0 - alpha, alpha, float3(offset));
        weight *= trilinear.x * trilinear.y * trilinear.z;

        float3 irradiance = irradianceAtlas.SampleLevel(LinearClamp, DdgiAtlasUv(coord, normal, DdgiIrradianceTexels,
                                                                                irradianceSize.xy), 0).rgb;
        sum += irradiance * weight;
        weightSum += weight;
    }

    return weightSum > 1e-5 ? sum / weightSum : 0.0;
}

#endif
