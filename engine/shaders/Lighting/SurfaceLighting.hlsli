#ifndef ATMOS_SURFACE_LIGHTING_HLSLI
#define ATMOS_SURFACE_LIGHTING_HLSLI

#include "Lighting/AmbientOcclusion.hlsli"
#include "Lighting/BRDF.hlsli"
#include "Lighting/ContactShadows.hlsli"
#include "Lighting/DDGI.hlsli"
#include "Lighting/ImageBasedLighting.hlsli"
#include "Lighting/LightClusters.hlsli"
#include "Lighting/ReflectionProbes.hlsli"
#include "Lighting/Shadows.hlsli"

// Shared by deferred lighting, forward transparents and probe captures:
//   direct    sun + clustered local lights, shadow maps, optional contact shadows
//   indirect  sky irradiance (diffuse) and SSR over probes over sky (specular), with optional
//             screen-space AO, bent normals and specular occlusion (deferred only)

// BRDF times NoL for one light direction.
float3 EvaluateBRDF(Surface surface, float3 lightDirection)
{
    float3 halfVector = normalize(surface.view + lightDirection);
    float NoV = abs(dot(surface.normal, surface.view)) + 1e-5;
    float NoL = saturate(dot(surface.normal, lightDirection));
    float NoH = saturate(dot(surface.normal, halfVector));
    float VoH = saturate(dot(surface.view, halfVector));

    float alpha = surface.roughness * surface.roughness;
    float3 F = F_Schlick(surface.f0, VoH);
    float3 specular = D_GGX(NoH, alpha) * V_SmithGGXCorrelated(NoV, NoL, alpha) * F * surface.energyCompensation;
    float3 diffuse = surface.diffuseColor * Fd_Lambert() * (1.0 - F);

    return (diffuse + specular) * NoL;
}

// Inverse-square falloff windowed to zero at the light's range (Karis 2013).
float GetDistanceAttenuation(float distanceSquared, float range)
{
    float ratio = distanceSquared / (range * range);
    float window = saturate(1.0 - ratio * ratio);
    return window * window / max(distanceSquared, 1e-4);
}

float GetSpotAttenuation(LightData light, float3 lightDirection)
{
    float cosAngle = dot(-lightDirection, light.direction);
    float attenuation = saturate(cosAngle * light.spotScale + light.spotOffset);
    return attenuation * attenuation;
}

// The deferred pass's ray-traced shadow mask: sun in x, three local lights in y, z, w.
bool HasShadowMask()
{
    return Lighting.rtShadowMaskIndex != NoResource && !IsProbeCapture();
}

float LoadShadowMask(float2 pixel, uint channel)
{
    Texture2D<float4> mask = ResourceDescriptorHeap[Lighting.rtShadowMaskIndex];
    return mask[uint2(pixel)][channel];
}

float3 EvaluateLocalLight(Surface surface, LightData light, ContactShadowInputs contact, float2 pixel)
{
    float3 toLight = light.position - surface.position;
    float distanceSquared = dot(toLight, toLight);

    if (distanceSquared > light.range * light.range)
        return 0.0;

    float distance = sqrt(distanceSquared);
    float3 lightDirection = toLight / distance;
    float attenuation = GetDistanceAttenuation(distanceSquared, light.range);

    if (light.type == LightTypeSpot)
        attenuation *= GetSpotAttenuation(light, lightDirection);

    if (attenuation <= 0.0 || dot(surface.normal, lightDirection) <= 0.0)
        return 0.0;

    float shadow;

    if (HasShadowMask() && light.rtShadowChannel != NoShadow)
    {
        shadow = LoadShadowMask(pixel, light.rtShadowChannel);  // ray tracing already resolves contact
    }
    else
    {
        shadow = SampleLocalShadow(light, surface.position, surface.normal);

        // Contact shadows only refine lights that already cast shadow-map shadows.
        if (contact.enabled && shadow > 0.0 && light.shadowViewIndex != NoShadow)
            shadow = min(shadow, TraceContactShadow(contact, surface.position, lightDirection, distance));
    }

    return EvaluateBRDF(surface, lightDirection) * light.color * attenuation * shadow;
}

float3 EvaluateSun(Surface surface, float viewDepth, ContactShadowInputs contact, float2 pixel)
{
    if (Lighting.sunIntensity <= 0.0 || dot(surface.normal, Lighting.sunDirection) <= 0.0)
        return 0.0;

    float shadow;

    if (HasShadowMask())
    {
        shadow = LoadShadowMask(pixel, 0);
    }
    else
    {
        shadow = SampleSunShadow(surface.position, surface.normal, viewDepth);

        if (contact.enabled && shadow > 0.0)
            shadow = min(shadow, TraceContactShadow(contact, surface.position, Lighting.sunDirection, contact.length));
    }

    return EvaluateBRDF(surface, Lighting.sunDirection) * Lighting.sunColor * Lighting.sunIntensity * shadow;
}

float3 EvaluateDirectLighting(Surface surface, float2 pixel, float viewDepth, ContactShadowInputs contact)
{
    float3 color = EvaluateSun(surface, viewDepth, contact, pixel);

    // Probe faces are not the camera the light grid was built for: test every light instead.
    if (IsProbeCapture())
    {
        for (uint i = 0; i < Lighting.lightCount; ++i)
            color += EvaluateLocalLight(surface, LoadLight(i), contact, pixel);

        return color;
    }

    uint clusterIndex = GetClusterIndex(GetClusterCoordinate(pixel, viewDepth));
    uint lightCount = GetClusterLightCount(clusterIndex);

    for (uint i = 0; i < lightCount; ++i)
        color += EvaluateLocalLight(surface, LoadLight(GetClusterLightIndex(clusterIndex, i)), contact, pixel);

    return color;
}

// Screen-space terms for indirect lighting; the defaults mean "none".
struct IndirectInputs
{
    bool hasScreenSpaceAO;
    float ambientOcclusion;    // GTAO visibility
    float3 bentNormal;         // world space, average unoccluded direction
    float3 geometricNormal;    // without normal maps: offsets the DDGI lookup
    float3 ssrRadiance;
    float ssrConfidence;       // share of SSR rays that hit something on screen
    float3 ssgiRadiance;       // SSGI: average diffuse radiance of the rays that hit
    float ssgiConfidence;      // share of SSGI rays that hit something on screen
};

IndirectInputs MakeIndirectInputs(Surface surface)
{
    IndirectInputs inputs;
    inputs.hasScreenSpaceAO = false;
    inputs.ambientOcclusion = 1.0;
    inputs.bentNormal = surface.normal;
    inputs.geometricNormal = surface.normal;
    inputs.ssrRadiance = 0.0;
    inputs.ssrConfidence = 0.0;
    inputs.ssgiRadiance = 0.0;
    inputs.ssgiConfidence = 0.0;
    return inputs;
}

struct IndirectLighting
{
    float3 diffuse;
    float3 specular;
    float3 reflectedRadiance;  // specular radiance before the BRDF scale (Reflections view)
    float3 irradiance;         // diffuse irradiance / PI before albedo and AO (Global Illumination view)
    float occlusion;           // min(material AO, GTAO)
};

IndirectLighting EvaluateIndirectLighting(Surface surface, IndirectInputs inputs)
{
    IndirectLighting result;
    result.occlusion = min(surface.occlusion, inputs.ambientOcclusion);

    float NoV = saturate(dot(surface.normal, surface.view));
    float3 kS = F_SchlickRoughness(surface.f0, NoV, surface.roughness);

    // Diffuse: the DDGI probes (sky and bounced light, occluded by the scene), else the sky's
    // irradiance; along the bent normal, with multi-bounce AO for the small scale.
    result.irradiance = 0.0;

    if (IsDdgiEnabled())
        result.irradiance = SampleDdgiIrradiance(surface.position, inputs.bentNormal, inputs.geometricNormal, surface.view);
    else if (Lighting.imageBasedLightingEnabled)
        result.irradiance = EvaluateIrradiance(inputs.bentNormal) * Lighting.ambientIntensity;

    // SSGI replaces the sky where its rays found something on screen.
    result.irradiance = lerp(result.irradiance, inputs.ssgiRadiance, inputs.ssgiConfidence);

    result.diffuse = surface.diffuseColor * result.irradiance * (1.0 - kS) * MultiBounceAO(result.occlusion, surface.diffuseColor);

    // Specular: SSR over probes over sky. SSR traced its own visibility; the environment is occluded
    // by the visibility cone when screen-space AO provides one, else by the AO value itself.
    float3 reflection = reflect(-surface.view, surface.normal);
    float specularOcclusion = result.occlusion;

    if (inputs.hasScreenSpaceAO && (Lighting.flags & LightingFlagSpecularOcclusion))
    {
        specularOcclusion = min(surface.occlusion,
                                ComputeSpecularOcclusion(inputs.ambientOcclusion, inputs.bentNormal, reflection, surface.roughness));
    }

    float3 environment = SampleSpecularEnvironment(surface.position, reflection, surface.roughness) * specularOcclusion;
    result.reflectedRadiance = lerp(environment, inputs.ssrRadiance, inputs.ssrConfidence);

    Texture2D<float2> brdfLut = ResourceDescriptorHeap[Lighting.brdfLutIndex];
    float2 scaleBias = brdfLut.SampleLevel(LinearClamp, float2(NoV, surface.roughness), 0);
    result.specular = result.reflectedRadiance * (surface.f0 * scaleBias.x + scaleBias.y) * surface.energyCompensation;
    return result;
}

// Everything, without screen-space terms (transparents).
float3 EvaluateLighting(Surface surface, float2 pixel, float viewDepth)
{
    IndirectLighting indirect = EvaluateIndirectLighting(surface, MakeIndirectInputs(surface));
    return EvaluateDirectLighting(surface, pixel, viewDepth, NoContactShadows()) + indirect.diffuse + indirect.specular;
}

#endif
