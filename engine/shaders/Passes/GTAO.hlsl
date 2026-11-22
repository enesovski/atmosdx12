#include "Common.hlsli"
#include "Scene/GBuffer.hlsli"

// Ground-truth ambient occlusion (Jimenez et al. 2016, "Practical Real-Time Strategies for Accurate
// Indirect Occlusion"), with the horizon integration and bent normals of Intel's XeGTAO.
// Half resolution: half-resolution pixel i samples the full-resolution pixel 2i.
//   CSMain      per pixel: slices through the view vector; in each, find the highest horizon on both
//               sides within the radius, then integrate cosine-weighted visibility between them
//   CSDenoise   4x4 depth-aware box blur (the noise pattern repeats every 4 pixels)
//   CSTemporal  history reprojected with the motion vectors, clamped to the neighbourhood
// Output: RGBA16F world-space bent normal, visibility.

// Mirrors GtaoConstants in screenspace/AmbientOcclusion.cpp.
struct GtaoConstants
{
    uint depthIndex;
    uint normalIndex;
    uint velocityIndex;
    uint inputIndex;
    uint historyIndex;
    uint outputUav;
    uint outputWidth;
    uint outputHeight;
    float radius;
    float power;
    uint frameIndex;
    uint reset;
};

ConstantBuffer<GtaoConstants> Constants : register(b0);

static const uint SliceCount = 2;
static const uint StepsPerSide = 6;
static const uint TemporalRotations = 6;
static const float FalloffRange = 0.615;        // share of the radius over which occluders fade out
static const float PixelTooCloseThreshold = 1.3;
static const float HalfPi = 1.5707963;

uint2 GetFullPixel(uint2 halfPixel)
{
    return min(halfPixel * 2, uint2(View.viewportSize) - 1);
}

// 4x4 ordered-dither index in [0, 16): neighbours get maximally different values.
float Bayer4x4(uint2 pixel)
{
    static const uint pattern[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
    return pattern[(pixel.y & 3) * 4 + (pixel.x & 3)];
}

// Rotation taking unit vector `from` onto `to` (Moller & Hughes 1999), for column vectors.
float3x3 RotationFromTo(float3 from, float3 to)
{
    float e = dot(from, to);
    float3 v = cross(from, to);
    float h = 1.0 / (1.0 + e);
    float hvx = h * v.x;
    float hvz = h * v.z;
    float hvxy = hvx * v.y;
    float hvxz = hvx * v.z;
    float hvyz = hvz * v.y;

    return float3x3(e + hvx * v.x, hvxy - v.z, hvxz + v.y,
                    hvxy + v.z, e + h * v.y * v.y, hvyz - v.x,
                    hvxz - v.y, hvyz + v.x, e + hvz * v.z);
}

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(Constants.outputWidth, Constants.outputHeight)))
        return;

    RWTexture2D<float4> output = ResourceDescriptorHeap[Constants.outputUav];
    Texture2D<float> depthTexture = ResourceDescriptorHeap[Constants.depthIndex];
    Texture2D<float4> normals = ResourceDescriptorHeap[Constants.normalIndex];

    uint2 fullPixel = GetFullPixel(id.xy);
    float depth = depthTexture[fullPixel];
    float3 worldNormal = DecodeOctahedral(normals[fullPixel].xy);

    if (depth <= 0.0)
    {
        output[id.xy] = float4(worldNormal, 1.0);
        return;
    }

    float2 uv = (fullPixel + 0.5) * View.inverseViewportSize;
    float3 position = ReconstructViewPosition(uv, depth) * 0.99999;  // a hair toward the eye against self-occlusion
    float3 viewVector = normalize(-position);
    float3 normal = normalize(WorldToViewDirection(worldNormal));

    // The radius projected to full-resolution pixels.
    float screenRadius = Constants.radius * View.projection._11 * 0.5 * View.viewportSize.x / position.z;

    if (screenRadius < 1.0)
    {
        output[id.xy] = float4(worldNormal, 1.0);
        return;
    }

    screenRadius = min(screenRadius, 0.25 * View.viewportSize.x);

    float falloffRange = FalloffRange * Constants.radius;
    float falloffFrom = Constants.radius * (1.0 - FalloffRange);
    float falloffMul = -1.0 / falloffRange;
    float falloffAdd = falloffFrom / falloffRange + 1.0;
    float minStep = PixelTooCloseThreshold / screenRadius;

    // 16 spatial x 6 temporal slice rotations; the step jitter uses the transposed pattern.
    float temporal = (Constants.frameIndex % TemporalRotations) / (float)TemporalRotations;
    float sliceNoise = (Bayer4x4(id.xy) + temporal) / 16.0;
    float stepNoise = frac(Bayer4x4(id.yx + uint2(1, 2)) / 16.0 + temporal * 0.618);

    float visibility = 0.0;
    float3 bentNormal = 0.0;

    [unroll]
    for (uint slice = 0; slice < SliceCount; ++slice)
    {
        float phi = (slice + sliceNoise) * PI / SliceCount;
        float cosPhi = cos(phi);
        float sinPhi = sin(phi);
        float2 omega = float2(cosPhi, -sinPhi) * screenRadius;  // screen y points down
        float3 direction = float3(cosPhi, sinPhi, 0.0);

        float3 orthoDirection = direction - dot(direction, viewVector) * viewVector;
        float3 axis = normalize(cross(orthoDirection, viewVector));
        float3 projectedNormal = normal - axis * dot(normal, axis);
        float projectedLength = length(projectedNormal);

        float signNormal = sign(dot(orthoDirection, projectedNormal));
        float cosNormal = saturate(dot(projectedNormal, viewVector) / max(projectedLength, 1e-5));
        float n = signNormal * acos(cosNormal);

        float lowHorizonCos0 = cos(n + HalfPi);
        float lowHorizonCos1 = cos(n - HalfPi);
        float horizonCos0 = lowHorizonCos0;
        float horizonCos1 = lowHorizonCos1;

        [unroll]
        for (uint step = 0; step < StepsPerSide; ++step)
        {
            float s = (step + stepNoise) / StepsPerSide;
            s = s * s + minStep;
            float2 offset = round(s * omega) * View.inverseViewportSize;

            float2 uv0 = uv + offset;
            float2 uv1 = uv - offset;
            float3 delta0 = ReconstructViewPosition(uv0, depthTexture.SampleLevel(PointClamp, uv0, 0)) - position;
            float3 delta1 = ReconstructViewPosition(uv1, depthTexture.SampleLevel(PointClamp, uv1, 0)) - position;
            float distance0 = max(length(delta0), 1e-4);
            float distance1 = max(length(delta1), 1e-4);

            // Occluders fade out toward the radius; samples off screen count as unoccluded.
            float weight0 = all(saturate(uv0) == uv0) ? saturate(distance0 * falloffMul + falloffAdd) : 0.0;
            float weight1 = all(saturate(uv1) == uv1) ? saturate(distance1 * falloffMul + falloffAdd) : 0.0;
            float sampleCos0 = lerp(lowHorizonCos0, dot(delta0 / distance0, viewVector), weight0);
            float sampleCos1 = lerp(lowHorizonCos1, dot(delta1 / distance1, viewVector), weight1);

            horizonCos0 = max(horizonCos0, sampleCos0);
            horizonCos1 = max(horizonCos1, sampleCos1);
        }

        float h0 = -acos(clamp(horizonCos1, -1.0, 1.0));
        float h1 = acos(clamp(horizonCos0, -1.0, 1.0));
        h0 = n + clamp(h0 - n, -HalfPi, HalfPi);
        h1 = n + clamp(h1 - n, -HalfPi, HalfPi);

        // Cosine-weighted visibility between the horizons, with the normal projected into the slice.
        float sinN = sin(n);
        float arc0 = (cosNormal + 2.0 * h0 * sinN - cos(2.0 * h0 - n)) / 4.0;
        float arc1 = (cosNormal + 2.0 * h1 * sinN - cos(2.0 * h1 - n)) / 4.0;
        visibility += projectedLength * (arc0 + arc1);

        // Bent normal: the visibility-weighted mean direction of the slice (XeGTAO).
        float t0 = (6.0 * sin(h0 - n) - sin(3.0 * h0 - n) + 6.0 * sin(h1 - n) - sin(3.0 * h1 - n) + 16.0 * sinN -
                    3.0 * (sin(h0 + n) + sin(h1 + n))) / 12.0;
        float t1 = (-cos(3.0 * h0 - n) - cos(3.0 * h1 - n) + 8.0 * cos(n) - 3.0 * (cos(h0 + n) + cos(h1 + n))) / 12.0;
        float3 localBent = float3(direction.x * t0, direction.y * t0, -t1);
        bentNormal += mul(RotationFromTo(float3(0.0, 0.0, -1.0), viewVector), localBent) * projectedLength;
    }

    visibility = pow(saturate(visibility / SliceCount), Constants.power);

    float bentLength = length(bentNormal);
    float3 worldBent = bentLength > 1e-4 ? normalize(ViewToWorldDirection(bentNormal / bentLength)) : worldNormal;
    output[id.xy] = float4(worldBent, visibility);
}

[numthreads(8, 8, 1)]
void CSDenoise(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(Constants.outputWidth, Constants.outputHeight)))
        return;

    Texture2D<float> depthTexture = ResourceDescriptorHeap[Constants.depthIndex];
    Texture2D<float4> input = ResourceDescriptorHeap[Constants.inputIndex];
    RWTexture2D<float4> output = ResourceDescriptorHeap[Constants.outputUav];

    float centerDepth = depthTexture[GetFullPixel(id.xy)];

    if (centerDepth <= 0.0)
    {
        output[id.xy] = input[id.xy];
        return;
    }

    float centerLinear = GetLinearDepth(centerDepth);
    int2 maxPixel = int2(Constants.outputWidth, Constants.outputHeight) - 1;
    float4 sum = 0.0;
    float weightSum = 0.0;

    // A 4x4 window covers the whole noise pattern once.
    [unroll]
    for (int y = -1; y <= 2; ++y)
    {
        [unroll]
        for (int x = -1; x <= 2; ++x)
        {
            uint2 pixel = uint2(clamp(int2(id.xy) + int2(x, y), 0, maxPixel));
            float sampleDepth = depthTexture[GetFullPixel(pixel)];
            float delta = abs(GetLinearDepth(sampleDepth) - centerLinear) / centerLinear;
            float weight = sampleDepth > 0.0 ? exp2(-delta * 60.0) : 0.0;
            sum += input[pixel] * weight;
            weightSum += weight;
        }
    }

    float4 result = sum / max(weightSum, 1e-4);
    result.xyz = normalize(result.xyz + 1e-5);
    output[id.xy] = result;
}

[numthreads(8, 8, 1)]
void CSTemporal(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(Constants.outputWidth, Constants.outputHeight)))
        return;

    Texture2D<float4> input = ResourceDescriptorHeap[Constants.inputIndex];
    RWTexture2D<float4> output = ResourceDescriptorHeap[Constants.outputUav];
    float4 current = input[id.xy];

    uint2 fullPixel = GetFullPixel(id.xy);
    Texture2D<float2> velocityTexture = ResourceDescriptorHeap[Constants.velocityIndex];
    float2 uv = (fullPixel + 0.5) * View.inverseViewportSize;
    float2 previousUv = uv - velocityTexture[fullPixel];

    if (Constants.reset || any(previousUv < 0.0) || any(previousUv > 1.0))
    {
        output[id.xy] = current;
        return;
    }

    // History texel i is centered on full pixel 2i, half a full pixel left of its texture-space center.
    Texture2D<float4> historyTexture = ResourceDescriptorHeap[Constants.historyIndex];
    float4 history = historyTexture.SampleLevel(LinearClamp, previousUv + 0.5 * View.inverseViewportSize, 0);

    // Clamp to the neighbourhood, so disoccluded pixels do not keep stale occlusion.
    int2 maxPixel = int2(Constants.outputWidth, Constants.outputHeight) - 1;
    float4 minimum = current;
    float4 maximum = current;

    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            float4 value = input[uint2(clamp(int2(id.xy) + int2(x, y), 0, maxPixel))];
            minimum = min(minimum, value);
            maximum = max(maximum, value);
        }
    }

    history = clamp(history, minimum, maximum);

    // Faster response while things move: velocity in full-resolution pixels.
    float speed = length(velocityTexture[fullPixel] * View.viewportSize);
    float currentWeight = lerp(0.1, 0.3, saturate(speed / 16.0));
    float4 result = lerp(history, current, currentWeight);
    result.xyz = normalize(result.xyz + 1e-5);
    output[id.xy] = result;
}
