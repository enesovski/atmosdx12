#ifndef ATMOS_AMBIENT_OCCLUSION_HLSLI
#define ATMOS_AMBIENT_OCCLUSION_HLSLI

#include "Lighting/LightingCommon.hlsli"

// How ambient occlusion is applied to indirect lighting (the AO itself comes from Passes/GTAO.hlsl).

// Multi-bounce approximation (Jimenez et al. 2016, "Practical Real-Time Strategies for Accurate
// Indirect Occlusion"): light bounces between the occluders, so bright albedo loses less light.
float3 MultiBounceAO(float visibility, float3 albedo)
{
    float3 a = 2.0404 * albedo - 0.3324;
    float3 b = -4.7951 * albedo + 0.6417;
    float3 c = 2.7552 * albedo + 0.6903;
    return max(visibility, ((visibility * a + b) * visibility + c) * visibility);
}

// Overlap of two cones as a fraction of the smaller one, from their half-angles and the angle between
// their axes (Oat & Sander 2007, smoothstep approximation as in Unreal).
float ApproximateConeConeIntersection(float halfAngle0, float halfAngle1, float angleBetween)
{
    float angleDifference = abs(halfAngle0 - halfAngle1);
    float range = max(halfAngle0 + halfAngle1 - angleDifference, 1e-4);
    return smoothstep(0.0, 1.0, 1.0 - saturate((angleBetween - angleDifference) / range));
}

// Specular occlusion from the visibility cone (GTSO, Jimenez et al. 2016): a cone around the bent
// normal whose cosine-weighted solid angle matches the AO (ao = sin^2 of its half-angle), intersected
// with a cone fitted to the GGX lobe around the reflection vector.
float ComputeSpecularOcclusion(float ambientOcclusion, float3 bentNormal, float3 reflection, float roughness)
{
    float cosVisibility = sqrt(saturate(1.0 - ambientOcclusion));
    float visibilityAngle = acos(cosVisibility);

    // GGX lobe as a cone: the Phong-equivalent exponent and the angle holding most of its energy (Lagarde 2014).
    float alpha = roughness * roughness;
    float phongExponent = max(2.0 / (alpha * alpha) - 2.0, 0.0);
    float cosSpecular = pow(0.244, 1.0 / (phongExponent + 1.0));
    float specularAngle = acos(cosSpecular);

    float angleBetween = acos(clamp(dot(bentNormal, reflection), -1.0, 1.0));
    float overlap = ApproximateConeConeIntersection(visibilityAngle, specularAngle, angleBetween);

    // A visibility cone narrower than the lobe can cover only its share of the lobe.
    float coverage = saturate((1.0 - cosVisibility) / max(1.0 - cosSpecular, 1e-4));
    return overlap * coverage;
}

#endif
