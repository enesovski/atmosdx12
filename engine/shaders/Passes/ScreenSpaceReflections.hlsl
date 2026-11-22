#include "Common.hlsli"
#include "Lighting/BRDF.hlsli"
#include "Scene/GBuffer.hlsli"

// Stochastic screen-space reflections (Stachowiak 2015, "Stochastic Screen-Space Reflections"),
// with the hierarchical Hi-Z traversal of AMD FidelityFX SSSR (graphics/screenspace/ScreenSpaceReflections.cpp):
//   CSTrace     half resolution: one GGX VNDF ray per pixel, traced through the Hi-Z's closest depth
//   CSResolve   full resolution: reuses the 4 nearest rays, weighted by this pixel's BRDF / the ray's pdf
//   CSTemporal  history reprojected (virtual point or surface motion) and clipped to the neighbourhood
// Radiance is an earlier frame's lit scene color at the hit, reprojected with that frame's camera.

// Mirrors SsrConstants in ScreenSpaceReflections.cpp.
struct SsrConstants
{
    uint depthIndex;
    uint normalIndex;
    uint materialIndex;
    uint hiZIndex;
    uint velocityIndex;
    uint inputIndex;
    uint hitDistanceIndex;
    uint historyIndex;
    uint previousColorIndex;
    uint outputUav;
    uint hitDistanceUav;
    uint frameIndex;
    float maxRoughness;
    float thickness;
    uint flags;
};

ConstantBuffer<SsrConstants> Constants : register(b0);

// The unjittered view-projection of the frame the previous color was copied in (resolve only).
struct SsrColorView
{
    float4x4 viewProjection;
};

ConstantBuffer<SsrColorView> ColorView : register(b2);

// Mirrors SsrFlags in ScreenSpaceReflections.cpp.
static const uint SsrFlagResetHistory = 1u << 0;
static const uint SsrFlagColorValid = 1u << 1;

static const uint HiZMipCount = 8;          // DepthPyramid::MipCount
static const uint MaxIterations = 64;
static const float LobeTrim = 0.15;         // drops the GGX tail: far less noise for a little energy
static const float RoughnessFadeRange = 0.1;
static const float MaxRayLength = 200.0;    // meters

struct PixelSurface
{
    bool valid;
    float depth;
    float3 position;   // world
    float3 normal;
    float3 view;       // toward the eye
    float roughness;
};

PixelSurface LoadSurface(uint2 pixel)
{
    Texture2D<float> depthTexture = ResourceDescriptorHeap[Constants.depthIndex];
    Texture2D<float4> normals = ResourceDescriptorHeap[Constants.normalIndex];
    Texture2D<float4> materials = ResourceDescriptorHeap[Constants.materialIndex];

    PixelSurface surface;
    surface.depth = depthTexture[pixel];
    surface.valid = surface.depth > 0.0;
    surface.position = ReconstructWorldPosition((pixel + 0.5) * View.inverseViewportSize, surface.depth);
    surface.normal = DecodeOctahedral(normals[pixel].xy);
    surface.view = normalize(View.cameraPosition - surface.position);
    surface.roughness = max(materials[pixel].g, MinRoughness);
    return surface;
}

// Orthonormal basis around n (Duff et al. 2017).
void BuildBasis(float3 n, out float3 t, out float3 b)
{
    float s = n.z >= 0.0 ? 1.0 : -1.0;
    float a = -1.0 / (s + n.z);
    float c = n.x * n.y * a;
    t = float3(1.0 + s * n.x * n.x * a, s * c, -s * n.x);
    b = float3(c, s + n.y * n.y * a, -n.y);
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

// pdf of the reflected direction under VNDF sampling: G1(V) D(H) / (4 NoV).
float GetRayPdf(float3 normal, float3 view, float3 light, float alpha)
{
    float3 halfVector = normalize(view + light);
    float NoV = max(dot(normal, view), 1e-4);
    float NoH = saturate(dot(normal, halfVector));
    return SmithG1(NoV, alpha) * D_GGX(NoH, alpha) / (4.0 * NoV);
}

// Hierarchical traversal in mip-0 pixel coordinates (xy) and device depth (z), both affine along the
// ray in screen space. Each step moves to the nearest cell boundary or to the cell's closest-depth
// plane; a whole cell skipped means a coarser level next, otherwise a finer one. Reverse-Z: larger
// depth is closer, and the ray goes away from the eye when its depth decreases.
float3 TraceHiZ(float3 origin, float3 direction, float maxT, out bool hit)
{
    Texture2D<float2> hiZ = ResourceDescriptorHeap[Constants.hiZIndex];

    float3 inverseDirection = select(direction != 0.0, 1.0 / direction, (float3)1e30);
    float2 floorOffset = select(direction.xy < 0.0, (float2)0.0, (float2)1.0);
    float2 boundaryNudge = select(direction.xy < 0.0, (float2)-0.005, (float2)0.005);

    // Step into the next mip-0 cell first, so the ray does not hit its own pixel.
    float2 firstBoundary = floor(origin.xy) + floorOffset + boundaryNudge;
    float2 firstT = (firstBoundary - origin.xy) * inverseDirection.xy;
    float t = min(firstT.x, firstT.y);
    float3 position = origin + t * direction;

    int mip = 0;
    uint iteration = 0;
    hit = false;

    while (iteration < MaxIterations && mip >= 0)
    {
        if (t > maxT || any(position.xy < 0.0) || any(position.xy >= View.viewportSize))
            return position;

        float cellSize = exp2((float)mip);
        float2 mipPosition = position.xy / cellSize;
        float surfaceDepth = hiZ.Load(int3(mipPosition, mip)).x;

        float2 boundary = (floor(mipPosition) + floorOffset) * cellSize + boundaryNudge;
        float3 planeT = (float3(boundary, surfaceDepth) - origin) * inverseDirection;
        planeT.z = direction.z < 0.0 ? planeT.z : 1e30;  // the depth plane only stops rays moving into it

        float tMin = min(min(planeT.x, planeT.y), planeT.z);
        bool inFront = position.z > surfaceDepth;
        bool skippedCell = asuint(tMin) != asuint(planeT.z) && inFront;

        t = inFront ? tMin : t;
        position = origin + t * direction;
        mip = skippedCell ? min(mip + 1, (int)HiZMipCount - 1) : mip - 1;
        ++iteration;
    }

    hit = mip < 0;
    return position;
}

// Packs the pdf into [0, 1) for UNORM storage.
float EncodePdf(float pdf) { return pdf / (1.0 + pdf); }
float DecodePdf(float encoded) { return encoded / max(1.0 - encoded, 1e-5); }

[numthreads(8, 8, 1)]
void CSTrace(uint3 id : SV_DispatchThreadID)
{
    uint2 halfSize = (uint2(View.viewportSize) + 1) / 2;

    if (any(id.xy >= halfSize))
        return;

    RWTexture2D<float4> output = ResourceDescriptorHeap[Constants.outputUav];

    // A different pixel of each 2x2 quad traces every frame.
    static const uint2 quadOffsets[4] = { uint2(0, 0), uint2(1, 1), uint2(1, 0), uint2(0, 1) };
    uint2 pixel = min(id.xy * 2 + quadOffsets[Constants.frameIndex & 3], uint2(View.viewportSize) - 1);
    PixelSurface surface = LoadSurface(pixel);

    if (!surface.valid || surface.roughness > Constants.maxRoughness)
    {
        output[id.xy] = 0.0;
        return;
    }

    // Sample a reflection direction from the visible GGX lobe.
    float alpha = surface.roughness * surface.roughness;
    float3 tangent, bitangent;
    BuildBasis(surface.normal, tangent, bitangent);
    float3 viewLocal = float3(dot(surface.view, tangent), dot(surface.view, bitangent), dot(surface.view, surface.normal));

    float2 u = float2(InterleavedGradientNoise(pixel, Constants.frameIndex),
                      InterleavedGradientNoise(pixel + float2(47.0, 17.0), Constants.frameIndex * 7 + 3));
    u.x *= 1.0 - LobeTrim;

    float3 halfLocal = SampleGgxVisibleNormal(viewLocal, alpha, u);
    float3 halfVector = tangent * halfLocal.x + bitangent * halfLocal.y + surface.normal * halfLocal.z;
    float3 direction = reflect(-surface.view, halfVector);

    if (dot(direction, surface.normal) <= 0.0)
    {
        output[id.xy] = 0.0;
        return;
    }

    float pdf = GetRayPdf(surface.normal, surface.view, direction, alpha);

    // Clip the ray where it would pass behind the near plane.
    float viewDepth = GetViewDepth(surface.position);
    float towardCamera = dot(direction, float3(View.view._13, View.view._23, View.view._33));
    float nearPlane = View.projection._43;
    float rayLength = towardCamera < 0.0 ? clamp((viewDepth - nearPlane * 2.0) / -towardCamera, 0.01, MaxRayLength) : MaxRayLength;

    float4 endClip = mul(float4(surface.position + direction * rayLength, 1.0), View.viewProjection);
    float3 end = float3(ClipToUv(endClip) * View.viewportSize, endClip.z / endClip.w);
    float3 origin = float3(pixel + 0.5, surface.depth);

    bool hit;
    float3 hitPosition = TraceHiZ(origin, end - origin, 1.0, hit);
    float confidence = 0.0;

    if (hit && all(hitPosition.xy >= 0.0) && all(hitPosition.xy < View.viewportSize) &&
        any(abs(hitPosition.xy - origin.xy) >= 2.0))
    {
        Texture2D<float> depthTexture = ResourceDescriptorHeap[Constants.depthIndex];
        Texture2D<float4> normals = ResourceDescriptorHeap[Constants.normalIndex];
        uint2 hitPixel = uint2(hitPosition.xy);
        float hitDepth = depthTexture[hitPixel];

        // Not the sky, not a back face, and not too far behind the surface the ray passed.
        if (hitDepth > 0.0 && dot(DecodeOctahedral(normals[hitPixel].xy), direction) < 0.0)
        {
            float behind = abs(GetLinearDepth(hitPosition.z) - GetLinearDepth(hitDepth));
            confidence = 1.0 - smoothstep(0.0, Constants.thickness, behind);

            float2 hitUv = hitPosition.xy * View.inverseViewportSize;
            float2 border = smoothstep(0.0, 0.05, hitUv) * (1.0 - smoothstep(0.95, 1.0, hitUv));
            confidence *= border.x * border.y;
        }
    }

    output[id.xy] = float4(hitPosition.xy * View.inverseViewportSize, confidence, EncodePdf(pdf));
}

[numthreads(8, 8, 1)]
void CSResolve(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(View.viewportSize)))
        return;

    RWTexture2D<float4> output = ResourceDescriptorHeap[Constants.outputUav];
    RWTexture2D<float> hitDistanceOutput = ResourceDescriptorHeap[Constants.hitDistanceUav];
    PixelSurface surface = LoadSurface(id.xy);

    if (!surface.valid || surface.roughness > Constants.maxRoughness || !(Constants.flags & SsrFlagColorValid))
    {
        output[id.xy] = 0.0;
        hitDistanceOutput[id.xy] = 0.0;
        return;
    }

    Texture2D<float4> rays = ResourceDescriptorHeap[Constants.inputIndex];
    Texture2D<float> depthTexture = ResourceDescriptorHeap[Constants.depthIndex];
    Texture2D<float4> previousColor = ResourceDescriptorHeap[Constants.previousColorIndex];
    int2 halfMax = int2((uint2(View.viewportSize) + 1) / 2) - 1;

    // This pixel's quad plus the three neighbouring quads on its side. Near-mirrors keep their own
    // quad: other directions have almost no BRDF weight there and only add noise.
    int2 quad = int2(id.xy / 2);
    int2 side = select((id.xy & 1) != 0, (int2)1, (int2)-1);
    int2 offsets[4] = { int2(0, 0), int2(side.x, 0), int2(0, side.y), side };
    uint sampleCount = surface.roughness < 0.1 ? 1 : 4;

    float alpha = surface.roughness * surface.roughness;
    float NoV = max(dot(surface.normal, surface.view), 1e-4);
    float3 radianceSum = 0.0;
    float weightSum = 0.0;
    float distanceSum = 0.0;
    float confidence = 0.0;

    for (uint i = 0; i < sampleCount; ++i)
    {
        float4 ray = rays[clamp(quad + offsets[i], 0, halfMax)];

        if (ray.z <= 0.0)
            continue;

        float3 hitPosition = ReconstructWorldPosition(ray.xy, depthTexture.SampleLevel(PointClamp, ray.xy, 0));
        float3 toHit = hitPosition - surface.position;
        float hitDistance = length(toHit);
        float3 light = toHit / max(hitDistance, 1e-4);
        float NoL = dot(surface.normal, light);

        if (NoL <= 0.0)
            continue;

        float4 previousClip = mul(float4(hitPosition, 1.0), ColorView.viewProjection);
        float2 previousUv = ClipToUv(previousClip);

        if (previousClip.w <= 0.0 || any(previousUv < 0.0) || any(previousUv > 1.0))
            continue;

        // This pixel's BRDF (without Fresnel) over the pdf the ray was drawn with.
        float3 halfVector = normalize(surface.view + light);
        float brdf = D_GGX(saturate(dot(surface.normal, halfVector)), alpha) * V_SmithGGXCorrelated(NoV, NoL, alpha);
        float weight = brdf * NoL / max(DecodePdf(ray.w), 1e-4);

        // Weighting by 1 / (1 + luma) keeps single bright hits from dominating (Karis).
        float3 radiance = previousColor.SampleLevel(LinearClamp, previousUv, 0).rgb;
        weight /= 1.0 + Luminance(radiance);

        radianceSum += radiance * weight;
        distanceSum += hitDistance * weight;
        weightSum += weight;
        confidence += ray.z;
    }

    float fade = saturate((Constants.maxRoughness - surface.roughness) / RoughnessFadeRange);
    confidence = weightSum > 0.0 ? confidence / sampleCount * fade : 0.0;

    output[id.xy] = weightSum > 0.0 ? float4(radianceSum / weightSum, confidence) : 0.0;
    hitDistanceOutput[id.xy] = weightSum > 0.0 ? distanceSum / weightSum : 0.0;
}

float3 RgbToYCoCg(float3 c)
{
    return float3(dot(c, float3(0.25, 0.5, 0.25)), dot(c, float3(0.5, 0.0, -0.5)), dot(c, float3(-0.25, 0.5, -0.25)));
}

float3 YCoCgToRgb(float3 c)
{
    return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

[numthreads(8, 8, 1)]
void CSTemporal(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(View.viewportSize)))
        return;

    Texture2D<float4> input = ResourceDescriptorHeap[Constants.inputIndex];
    RWTexture2D<float4> output = ResourceDescriptorHeap[Constants.outputUav];
    float4 current = input[id.xy];

    Texture2D<float> depthTexture = ResourceDescriptorHeap[Constants.depthIndex];
    float depth = depthTexture[id.xy];

    if (depth <= 0.0 || (Constants.flags & SsrFlagResetHistory))
    {
        output[id.xy] = current;
        return;
    }

    // Smooth surfaces reflect a virtual image behind the surface, which moves with parallax rather
    // than with the surface; rough ones are too blurry for that to matter.
    Texture2D<float4> materials = ResourceDescriptorHeap[Constants.materialIndex];
    Texture2D<float2> velocity = ResourceDescriptorHeap[Constants.velocityIndex];
    Texture2D<float> hitDistances = ResourceDescriptorHeap[Constants.hitDistanceIndex];

    float2 uv = (id.xy + 0.5) * View.inverseViewportSize;
    float2 surfaceUv = uv - velocity[id.xy];
    float2 previousUv = surfaceUv;
    float hitDistance = hitDistances[id.xy];
    float roughness = materials[id.xy].g;

    if (hitDistance > 0.0 && roughness < 0.3)
    {
        float3 position = ReconstructWorldPosition(uv, depth);
        float3 virtualPosition = position - normalize(View.cameraPosition - position) * hitDistance;
        float4 previousClip = mul(float4(virtualPosition, 1.0), View.previousViewProjection);

        if (previousClip.w > 0.0)
            previousUv = lerp(ClipToUv(previousClip), surfaceUv, saturate(roughness / 0.3));
    }

    if (any(previousUv < 0.0) || any(previousUv > 1.0))
    {
        output[id.xy] = current;
        return;
    }

    // Variance clipping in YCoCg (mean +- 1.25 sigma of the 3x3 neighbourhood), as in TAA.
    float4 mean = 0.0;
    float4 meanSquared = 0.0;
    int2 maxPixel = int2(View.viewportSize) - 1;

    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            float4 value = input[uint2(clamp(int2(id.xy) + int2(x, y), 0, maxPixel))];
            value.rgb = RgbToYCoCg(value.rgb);
            mean += value;
            meanSquared += value * value;
        }
    }

    mean /= 9.0;
    float4 sigma = sqrt(max(meanSquared / 9.0 - mean * mean, 0.0));
    float4 boxMin = mean - 1.25 * sigma;
    float4 boxMax = mean + 1.25 * sigma;

    Texture2D<float4> historyTexture = ResourceDescriptorHeap[Constants.historyIndex];
    float4 history = historyTexture.SampleLevel(LinearClamp, previousUv, 0);
    history.rgb = RgbToYCoCg(history.rgb);
    history = clamp(history, boxMin, boxMax);
    history.rgb = YCoCgToRgb(history.rgb);

    float speed = length((uv - previousUv) * View.viewportSize);
    float currentWeight = lerp(0.08, 0.25, saturate(speed / 16.0));
    output[id.xy] = max(lerp(history, current, currentWeight), 0.0);
}
