#include "Lighting/DDGI.hlsli"
#include "Lighting/SurfaceLighting.hlsli"
#include "RayTracing/RayTracing.hlsli"
#include "Sky/SkyModel.hlsli"

// DDGI probe update (graphics/gi/DdgiVolume.cpp), every frame:
//   CSTrace            raysPerProbe rays per probe. The first FixedRayCount are a fixed spherical Fibonacci
//                      set, used only to relocate and classify probes, so those decisions do not flicker;
//                      the rest are a randomly rotated set that feeds the blends. Hits are
//                      lit diffusely: sun and local lights, emission, and last frame's probes (so bounces
//                      accumulate over frames: infinite bounces). Misses see the sky. Back-face hits store
//                      no light and a short negative distance, which marks the probe as inside geometry.
//   CSBlendIrradiance  one group per probe: each texel averages the rays by cosine, then blends with its
//                      previous value (hysteresis) and fills the octahedral border for bilinear filtering
//   CSBlendDistance    the same for the distance moments, with a sharper lobe; half the probes per frame
//   CSUpdateProbes     moves probes out of walls (relocation) and switches off probes inside geometry or
//                      far from any surface (classification)
//   VSProbes/PSProbes  the GI Probes show flag: a sphere per probe, shaded by its irradiance
// Ray data: RGBA32F, x = ray, y = probe: radiance (rgb), hit distance (a; negative for back faces).

// Mirrors DdgiConstants in DdgiVolume.cpp.
struct DdgiConstants
{
    RayTracingSceneIndices scene;
    uint rayDataIndex;     // UAV (trace) or SRV (everything else)
    uint irradianceUav;
    uint distanceUav;
    uint probeDataUav;
    float4 rotation;       // quaternion that rotates this frame's ray set
    uint raysPerProbe;
    float hysteresis;
    uint flags;
    float probeRadius;     // GI Probes view: sphere radius in meters
};

ConstantBuffer<DdgiConstants> Constants : register(b0);

// Mirrors DdgiFlags in DdgiVolume.cpp.
static const uint DdgiFlagReset = 1u << 0;       // the volume is new: take this frame's rays as they are
static const uint DdgiFlagRelocation = 1u << 1;
static const uint DdgiFlagOddFrame = 1u << 2;     // distance blends alternate between odd and even probes

static const float BackfaceRatioInside = 0.25;  // probes seeing this many back faces are inside geometry

float3 RotateByQuaternion(float3 v, float4 q)
{
    return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v);
}

static const uint FixedRayCount = 32;  // DdgiVolume keeps raysPerProbe at least twice this

// Spherical Fibonacci set: index i of `count` evenly spread directions.
float3 GetFibonacciDirection(uint index, uint count)
{
    const float goldenRatio = 1.6180339887;
    float phi = 2.0 * PI * frac(index * (goldenRatio - 1.0));
    float cosTheta = 1.0 - (2.0 * index + 1.0) / count;
    float sinTheta = sqrt(saturate(1.0 - cosTheta * cosTheta));
    return float3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
}

// Rays below FixedRayCount never move (relocation, classification); the others rotate every frame.
float3 GetRayDirection(uint rayIndex)
{
    if (rayIndex < FixedRayCount)
        return GetFibonacciDirection(rayIndex, FixedRayCount);

    uint blendRays = Constants.raysPerProbe - FixedRayCount;
    return RotateByQuaternion(GetFibonacciDirection(rayIndex - FixedRayCount, blendRays), Constants.rotation);
}

bool IsReset()
{
    return (Constants.flags & DdgiFlagReset) != 0;
}

// On the volume's first frame the atlases and probe data hold nothing yet.
float3 GetProbeWorldPosition(uint probeIndex)
{
    float3 offset = IsReset() ? 0.0 : LoadDdgiProbeData(probeIndex).xyz;
    return DdgiProbePosition(DdgiProbeCoord(probeIndex), offset);
}

bool IsProbeActive(uint probeIndex)
{
    return IsReset() || LoadDdgiProbeData(probeIndex).w == DdgiProbeStateActive;
}

// Diffuse light leaving a hit toward the probe: direct (sun with a visibility ray, every local light with
// its shadow map) plus last frame's probes, times albedo, plus emission.
float3 ShadeProbeHit(HitSurface hit, float3 rayDirection)
{
    float3 albedo = hit.baseColor * (1.0 - hit.metallic);
    float3 origin = OffsetRayOrigin(hit.position, hit.geometricNormal);
    float3 light = 0.0;

    float sunCosine = dot(hit.normal, Lighting.sunDirection);

    if (Lighting.sunIntensity > 0.0 && sunCosine > 0.0)
    {
        float visibility = TraceVisibility(Constants.scene, MakeRay(origin, Lighting.sunDirection, 1e4));
        light += Lighting.sunColor * Lighting.sunIntensity * sunCosine * visibility;
    }

    for (uint i = 0; i < Lighting.lightCount; ++i)
    {
        LightData data = LoadLight(i);
        float3 toLight = data.position - hit.position;
        float distanceSquared = dot(toLight, toLight);

        if (distanceSquared > data.range * data.range)
            continue;

        float3 direction = toLight * rsqrt(distanceSquared);
        float cosine = dot(hit.normal, direction);

        if (cosine <= 0.0)
            continue;

        float attenuation = GetDistanceAttenuation(distanceSquared, data.range);

        if (data.type == LightTypeSpot)
            attenuation *= GetSpotAttenuation(data, direction);

        light += data.color * attenuation * cosine * SampleLocalShadow(data, hit.position, hit.normal);
    }

    // Lambert: radiance = albedo / PI * irradiance. The probes store irradiance / PI already.
    float3 bounce = IsReset() ? 0.0 : SampleDdgiIrradiance(hit.position, hit.normal, hit.geometricNormal, -rayDirection);
    return hit.emissive + albedo * (light / PI + bounce);
}

float3 GetSkyRadianceForProbes(float3 direction)
{
    if (!Lighting.imageBasedLightingEnabled)
        return 0.0;

    return GetSkyRadiance(direction, Lighting.sunDirection) * Lighting.ambientIntensity;
}

[numthreads(32, 1, 1)]
void CSTrace(uint3 id : SV_DispatchThreadID)
{
    uint rayIndex = id.x;
    uint probeIndex = id.y;

    if (rayIndex >= Constants.raysPerProbe || probeIndex >= DdgiProbeCount())
        return;

    RWTexture2D<float4> rayData = ResourceDescriptorHeap[Constants.rayDataIndex];
    float3 direction = GetRayDirection(rayIndex);
    float3 origin = GetProbeWorldPosition(probeIndex);

    RayHit hit = TraceClosest(Constants.scene, MakeRay(origin, direction, 1e4));

    if (!hit.hit)
    {
        rayData[id.xy] = float4(GetSkyRadianceForProbes(direction), 1e4);
        return;
    }

    // The cone of one ray out of the blend set: about sqrt(4 PI / N) radians wide.
    float coneWidth = hit.distance * sqrt(4.0 * PI / (Constants.raysPerProbe - FixedRayCount));
    HitSurface surface = LoadHitSurface(Constants.scene, hit, direction, coneWidth);

    if (!surface.frontFace)
    {
        rayData[id.xy] = float4(0.0, 0.0, 0.0, -0.2 * hit.distance);
        return;
    }

    rayData[id.xy] = float4(ShadeProbeHit(surface, direction), hit.distance);
}

// Fills one probe's octahedral border from its interior, so bilinear lookups wrap correctly
// (each edge mirrors the opposite half of its neighbouring edge).
uint2 GetBorderSource(uint2 texel, uint interior)
{
    uint last = interior + 1;
    bool2 low = texel == 0;
    bool2 high = texel == last;

    if ((low.x || high.x) && (low.y || high.y))
        return uint2(low.x ? interior : 1, low.y ? interior : 1);   // corners take the opposite corner

    if (low.y || high.y)
        return uint2(last - texel.x, low.y ? 1 : interior);          // top and bottom rows

    if (low.x || high.x)
        return uint2(low.x ? 1 : interior, last - texel.y);          // left and right columns

    return texel;
}

uint3 GetProbeGroupCoord(uint groupIndex)
{
    return DdgiProbeCoord(groupIndex);
}

// The probe's rays, loaded once per group: every texel loops over all of them.
static const uint MaxRaysPerProbe = 256;  // DdgiVolume clamps raysPerProbe to this
groupshared float3 SharedRayDirections[MaxRaysPerProbe];
groupshared float4 SharedRayValues[MaxRaysPerProbe];

void LoadProbeRays(uint probeIndex, uint threadIndex, uint threadCount)
{
    Texture2D<float4> rayData = ResourceDescriptorHeap[Constants.rayDataIndex];

    for (uint ray = threadIndex; ray < Constants.raysPerProbe; ray += threadCount)
    {
        SharedRayDirections[ray] = GetRayDirection(ray);
        SharedRayValues[ray] = rayData[uint2(ray, probeIndex)];
    }

    GroupMemoryBarrierWithGroupSync();
}

groupshared float4 SharedIrradiance[8][8];

[numthreads(8, 8, 1)]
void CSBlendIrradiance(uint3 groupId : SV_GroupID, uint3 threadId : SV_GroupThreadID, uint threadIndex : SV_GroupIndex)
{
    uint probeIndex = groupId.x;

    // Inactive probes keep their values; the whole group leaves before any barrier.
    if (!IsProbeActive(probeIndex))
        return;

    LoadProbeRays(probeIndex, threadIndex, 64);

    uint3 coord = DdgiProbeCoord(probeIndex);
    uint2 texel = threadId.xy;
    const uint interior = DdgiIrradianceTexels;
    bool isInterior = all(texel >= 1) && all(texel <= interior);

    RWTexture2DArray<float4> atlas = ResourceDescriptorHeap[Constants.irradianceUav];
    uint3 atlasTexel = uint3(coord.xy * (interior + 2) + texel, coord.z);
    bool active = IsProbeActive(probeIndex);

    if (isInterior)
    {
        float4 previous = atlas[atlasTexel];
        float4 result = previous;

        if (active)
        {
            float2 octahedral = ((float2(texel - 1) + 0.5) / interior) * 2.0 - 1.0;
            float3 texelDirection = DdgiOctDecode(octahedral);

            float3 sum = 0.0;
            float weightSum = 0.0;

            for (uint ray = FixedRayCount; ray < Constants.raysPerProbe; ++ray)
            {
                float weight = saturate(dot(texelDirection, SharedRayDirections[ray]));
                sum += SharedRayValues[ray].rgb * weight;
                weightSum += weight;
            }

            float3 current = weightSum > 0.0 ? sum / weightSum : 0.0;

            // Large changes (the sun moved, a light switched) converge faster. The threshold is well above
            // what one frame's ray noise moves a texel, or dim probes would never settle and would flicker.
            float hysteresis = IsReset() ? 0.0 : Constants.hysteresis;
            float previousLuminance = Luminance(previous.rgb);
            float change = abs(Luminance(current) - previousLuminance);

            if (change > max(1.0 * previousLuminance, 0.25))
                hysteresis = min(hysteresis, 0.85);

            result = float4(lerp(current, previous.rgb, hysteresis), 1.0);
        }

        atlas[atlasTexel] = result;
        SharedIrradiance[texel.y][texel.x] = result;
    }

    GroupMemoryBarrierWithGroupSync();

    if (!isInterior)
    {
        uint2 source = GetBorderSource(texel, interior);
        atlas[atlasTexel] = SharedIrradiance[source.y][source.x];
    }
}

groupshared float2 SharedDistance[16][16];

[numthreads(16, 16, 1)]
void CSBlendDistance(uint3 groupId : SV_GroupID, uint3 threadId : SV_GroupThreadID, uint threadIndex : SV_GroupIndex)
{
    uint probeIndex = groupId.x;

    // Distances change only when geometry or probes move: each probe blends them every other frame.
    bool otherHalf = (probeIndex & 1) != ((Constants.flags & DdgiFlagOddFrame) ? 1u : 0u);

    if (!IsProbeActive(probeIndex) || (otherHalf && !IsReset()))
        return;

    LoadProbeRays(probeIndex, threadIndex, 256);

    uint3 coord = DdgiProbeCoord(probeIndex);
    uint2 texel = threadId.xy;
    const uint interior = DdgiDistanceTexels;
    bool isInterior = all(texel >= 1) && all(texel <= interior);

    RWTexture2DArray<float2> atlas = ResourceDescriptorHeap[Constants.distanceUav];
    uint3 atlasTexel = uint3(coord.xy * (interior + 2) + texel, coord.z);
    bool active = IsProbeActive(probeIndex);

    if (isInterior)
    {
        float2 previous = atlas[atlasTexel];
        float2 result = previous;

        if (active)
        {
            float2 octahedral = ((float2(texel - 1) + 0.5) / interior) * 2.0 - 1.0;
            float3 texelDirection = DdgiOctDecode(octahedral);

            float2 sum = 0.0;
            float weightSum = 0.0;

            for (uint ray = FixedRayCount; ray < Constants.raysPerProbe; ++ray)
            {
                // A sharp lobe (cosine^50): distances only blend with nearby directions. Below a cosine
                // of 0.8 the weight is under 1e-5, so those rays are skipped.
                float cosine = dot(texelDirection, SharedRayDirections[ray]);

                if (cosine < 0.8)
                    continue;

                float weight = exp2(50.0 * log2(cosine));
                float distance = min(abs(SharedRayValues[ray].a), Lighting.ddgiMaxDistance);
                sum += float2(distance, distance * distance) * weight;
                weightSum += weight;
            }

            float2 current = weightSum > 0.0 ? sum / weightSum : float2(Lighting.ddgiMaxDistance, 0.0);
            float hysteresis = IsReset() ? 0.0 : Constants.hysteresis;
            result = lerp(current, previous, hysteresis);
        }

        atlas[atlasTexel] = result;
        SharedDistance[texel.y][texel.x] = result;
    }

    GroupMemoryBarrierWithGroupSync();

    if (!isInterior)
    {
        uint2 source = GetBorderSource(texel, interior);
        atlas[atlasTexel] = SharedDistance[source.y][source.x];
    }
}

[numthreads(64, 1, 1)]
void CSUpdateProbes(uint3 id : SV_DispatchThreadID)
{
    uint probeIndex = id.x;

    if (probeIndex >= DdgiProbeCount())
        return;

    RWStructuredBuffer<float4> probeData = ResourceDescriptorHeap[Constants.probeDataUav];
    Texture2D<float4> rayData = ResourceDescriptorHeap[Constants.rayDataIndex];
    float4 probe = probeData[probeIndex];

    if (IsReset())
        probe = float4(0.0, 0.0, 0.0, DdgiProbeStateActive);

    if (!(Constants.flags & DdgiFlagRelocation))
    {
        probeData[probeIndex] = float4(0.0, 0.0, 0.0, DdgiProbeStateActive);
        return;
    }

    uint backfaces = 0;
    float closestBackface = 1e30;
    float3 closestBackfaceDirection = 0.0;
    float closestFrontface = 1e30;
    float3 closestFrontfaceDirection = 0.0;

    for (uint ray = 0; ray < FixedRayCount; ++ray)
    {
        float distance = rayData[uint2(ray, probeIndex)].a;
        float3 direction = GetRayDirection(ray);

        if (distance < 0.0)
        {
            ++backfaces;
            float backfaceDistance = -distance * 5.0;  // undo the trace's 0.2 scale

            if (backfaceDistance < closestBackface)
            {
                closestBackface = backfaceDistance;
                closestBackfaceDirection = direction;
            }
        }
        else if (distance < closestFrontface)
        {
            closestFrontface = distance;
            closestFrontfaceDirection = direction;
        }
    }

    float spacing = MinDdgiSpacing();
    float3 offset = probe.xyz;
    bool inside = backfaces > BackfaceRatioInside * FixedRayCount;

    if (inside)
        offset += closestBackfaceDirection * (closestBackface + 0.1 * spacing);   // step through the nearest wall
    else if (closestFrontface < 0.2 * spacing)
        offset -= closestFrontfaceDirection * (0.2 * spacing - closestFrontface); // keep off nearby surfaces

    // Probes stay inside their own cell, so the grid lookup still finds them.
    float3 limit = 0.45 * Lighting.ddgiSpacing;
    offset = clamp(offset, -limit, limit);

    // Off: still inside geometry, or nothing within a cell diagonal (no surface ever samples it).
    float diagonal = length(Lighting.ddgiSpacing);
    bool useless = closestFrontface > diagonal && closestBackface > diagonal;
    probeData[probeIndex] = float4(offset, inside || useless ? DdgiProbeStateInactive : DdgiProbeStateActive);
}

struct ProbeVertex
{
    float4 position : SV_Position;
    float2 corner : TEXCOORD0;
    nointerpolation uint probeIndex : PROBE;
};

ProbeVertex VSProbes(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    static const float2 corners[6] = { float2(-1, -1), float2(-1, 1), float2(1, 1), float2(-1, -1), float2(1, 1), float2(1, -1) };
    float2 corner = corners[vertexId];

    float3 right = float3(View.view._11, View.view._21, View.view._31);
    float3 up = float3(View.view._12, View.view._22, View.view._32);
    float3 center = GetProbeWorldPosition(instanceId);

    ProbeVertex output;
    output.position = mul(float4(center + (right * corner.x + up * corner.y) * Constants.probeRadius, 1.0), View.viewProjection);
    output.corner = corner;
    output.probeIndex = instanceId;
    return output;
}

float4 PSProbes(ProbeVertex input) : SV_Target
{
    float radiusSquared = dot(input.corner, input.corner);

    if (radiusSquared > 1.0)
        discard;

    // The sphere's normal at this pixel, from the billboard's camera-facing frame.
    float3 right = float3(View.view._11, View.view._21, View.view._31);
    float3 up = float3(View.view._12, View.view._22, View.view._32);
    float3 forward = float3(View.view._13, View.view._23, View.view._33);
    float3 normal = normalize(right * input.corner.x + up * input.corner.y - forward * sqrt(1.0 - radiusSquared));

    if (LoadDdgiProbeData(input.probeIndex).w != DdgiProbeStateActive)
        return float4(0.4, 0.05, 0.05, 1.0);  // inactive: dark red

    Texture2DArray<float4> atlas = ResourceDescriptorHeap[Lighting.ddgiIrradianceIndex];
    float3 size;
    atlas.GetDimensions(size.x, size.y, size.z);
    float3 uv = DdgiAtlasUv(DdgiProbeCoord(input.probeIndex), normal, DdgiIrradianceTexels, size.xy);
    return float4(atlas.SampleLevel(LinearClamp, uv, 0).rgb, 1.0);
}
