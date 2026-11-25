#ifndef ATMOS_GGX_SAMPLING_HLSLI
#define ATMOS_GGX_SAMPLING_HLSLI

#include "Common.hlsli"
#include "Lighting/BRDF.hlsli"

// Importance sampling shared by SSR, ray-traced reflections and the path tracer.

// Orthonormal basis around n (Duff et al. 2017).
void BuildBasis(float3 n, out float3 t, out float3 b)
{
    float s = n.z >= 0.0 ? 1.0 : -1.0;
    float a = -1.0 / (s + n.z);
    float c = n.x * n.y * a;
    t = float3(1.0 + s * n.x * n.x * a, s * c, -s * n.x);
    b = float3(c, s + n.y * n.y * a, -n.y);
}

float3 ToWorld(float3 local, float3 t, float3 b, float3 n)
{
    return t * local.x + b * local.y + n * local.z;
}

// Visible-normal sampling of GGX (Heitz 2018); `viewLocal` is in the tangent frame (z = normal).
float3 SampleGgxVisibleNormal(float3 viewLocal, float alpha, float2 u)
{
    float3 vh = normalize(float3(alpha * viewLocal.x, alpha * viewLocal.y, viewLocal.z));
    float lengthSquared = vh.x * vh.x + vh.y * vh.y;
    float3 t1 = lengthSquared > 0.0 ? float3(-vh.y, vh.x, 0.0) * rsqrt(lengthSquared) : float3(1.0, 0.0, 0.0);
    float3 t2 = cross(vh, t1);

    float r = sqrt(u.x);
    float phi = 2.0 * PI * u.y;
    float p1 = r * cos(phi);
    float p2 = r * sin(phi);
    float s = 0.5 * (1.0 + vh.z);
    p2 = (1.0 - s) * sqrt(1.0 - p1 * p1) + s * p2;

    float3 nh = p1 * t1 + p2 * t2 + sqrt(max(0.0, 1.0 - p1 * p1 - p2 * p2)) * vh;
    return normalize(float3(alpha * nh.x, alpha * nh.y, max(0.0, nh.z)));
}

float SmithG1(float NoV, float alpha)
{
    float alpha2 = alpha * alpha;
    return 2.0 * NoV / (NoV + sqrt(alpha2 + (1.0 - alpha2) * NoV * NoV));
}

// pdf of a reflected direction under VNDF sampling: G1(V) D(H) / (4 NoV).
float GetGgxReflectionPdf(float3 normal, float3 view, float3 light, float alpha)
{
    float3 halfVector = normalize(view + light);
    float NoV = max(dot(normal, view), 1e-4);
    float NoH = saturate(dot(normal, halfVector));
    return SmithG1(NoV, alpha) * D_GGX(NoH, alpha) / (4.0 * NoV);
}

// Reflection direction drawn from the visible GGX lobe around `normal`.
float3 SampleGgxReflection(float3 normal, float3 view, float alpha, float2 u)
{
    float3 tangent, bitangent;
    BuildBasis(normal, tangent, bitangent);
    float3 viewLocal = float3(dot(view, tangent), dot(view, bitangent), dot(view, normal));
    float3 halfVector = ToWorld(SampleGgxVisibleNormal(viewLocal, alpha, u), tangent, bitangent, normal);
    return reflect(-view, halfVector);
}

// Cosine-weighted hemisphere direction around `normal` (pdf = NoL / PI).
float3 SampleCosineHemisphere(float3 normal, float2 u)
{
    float r = sqrt(u.x);
    float phi = 2.0 * PI * u.y;
    float3 local = float3(r * cos(phi), r * sin(phi), sqrt(max(0.0, 1.0 - u.x)));

    float3 tangent, bitangent;
    BuildBasis(normal, tangent, bitangent);
    return ToWorld(local, tangent, bitangent, normal);
}

// Direction inside a cone of half-angle acos(cosMax) around `axis`, uniform in solid angle.
float3 SampleCone(float3 axis, float cosMax, float2 u)
{
    float cosTheta = lerp(1.0, cosMax, u.x);
    float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));
    float phi = 2.0 * PI * u.y;

    float3 tangent, bitangent;
    BuildBasis(axis, tangent, bitangent);
    return ToWorld(float3(sinTheta * cos(phi), sinTheta * sin(phi), cosTheta), tangent, bitangent, axis);
}

// Uniform point on a unit sphere.
float3 SampleSphere(float2 u)
{
    float z = 1.0 - 2.0 * u.x;
    float r = sqrt(max(0.0, 1.0 - z * z));
    float phi = 2.0 * PI * u.y;
    return float3(r * cos(phi), r * sin(phi), z);
}

#endif
