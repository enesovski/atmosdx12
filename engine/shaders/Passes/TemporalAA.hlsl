#include "Common.hlsli"

// Temporal anti-aliasing with upsampling (Karis 2014, "High Quality Temporal Supersampling";
// Unreal's TAAU). Every frame renders with a different sub-pixel jitter; this pass accumulates those
// samples into a history at the output resolution:
//   1. reconstruct the current frame at the output pixel from a 3x3 neighborhood of jittered samples
//   2. reproject the history with the motion of the closest surface in that neighborhood
//   3. clip the history to the neighborhood's color range (in YCoCg) so stale colors cannot ghost
//   4. blend a small share of the current frame in, in a tonemapped space so fireflies do not dominate

// Mirrors TemporalAAConstants in postprocess/TemporalAA.cpp.
struct TemporalAAConstants
{
    uint sceneColorIndex;  // render resolution, jittered
    uint depthIndex;
    uint velocityIndex;
    uint historyIndex;     // previous output
    uint outputUav;
    uint reset;
    float2 outputSize;
};

ConstantBuffer<TemporalAAConstants> Constants : register(b0);

static const float BaseCurrentWeight = 0.12;
static const float MinCurrentWeight = 0.03;
static const float ClipGamma = 1.25;  // neighborhood range in standard deviations

float3 RgbToYCoCg(float3 c)
{
    return float3(dot(c, float3(0.25, 0.5, 0.25)), dot(c, float3(0.5, 0.0, -0.5)), dot(c, float3(-0.25, 0.5, -0.25)));
}

float3 YCoCgToRgb(float3 c)
{
    return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

// Reversible tonemap: blending in this space keeps single bright samples from flickering.
float3 CompressRange(float3 color)
{
    return color / (1.0 + Luminance(color));
}

float3 ExpandRange(float3 color)
{
    return color / max(1.0 - Luminance(color), 1e-4);
}

// Catmull-Rom history fetch in five bilinear taps (Jimenez 2016); sharper than bilinear, so the
// history does not blur a little more every frame.
float3 SampleHistory(Texture2D<float4> history, float2 uv)
{
    float2 position = uv * Constants.outputSize;
    float2 center = floor(position - 0.5) + 0.5;
    float2 f = position - center;

    float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    float2 w3 = f * f * (-0.5 + 0.5 * f);
    float2 w12 = w1 + w2;

    float2 inverseSize = 1.0 / Constants.outputSize;
    float2 uv0 = (center - 1.0) * inverseSize;
    float2 uv3 = (center + 2.0) * inverseSize;
    float2 uv12 = (center + w2 / w12) * inverseSize;

    float3 result = history.SampleLevel(LinearClamp, float2(uv12.x, uv0.y), 0).rgb * (w12.x * w0.y)
                  + history.SampleLevel(LinearClamp, float2(uv0.x, uv12.y), 0).rgb * (w0.x * w12.y)
                  + history.SampleLevel(LinearClamp, uv12, 0).rgb * (w12.x * w12.y)
                  + history.SampleLevel(LinearClamp, float2(uv3.x, uv12.y), 0).rgb * (w3.x * w12.y)
                  + history.SampleLevel(LinearClamp, float2(uv12.x, uv3.y), 0).rgb * (w12.x * w3.y);

    float weight = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    return max(result / weight, 0.0);
}

// Moves `history` toward the box center until it is inside the box (Playdead's clip, not a clamp,
// which keeps the hue).
float3 ClipToBox(float3 history, float3 boxMin, float3 boxMax)
{
    float3 center = 0.5 * (boxMax + boxMin);
    float3 extent = 0.5 * (boxMax - boxMin) + 1e-5;
    float3 offset = history - center;
    float3 units = abs(offset / extent);
    float maxUnit = max(units.x, max(units.y, units.z));
    return maxUnit > 1.0 ? center + offset / maxUnit : history;
}

// Camera-only motion of a depth sample, for pixels without geometry motion vectors (the sky).
float2 ReprojectCamera(float2 renderPixel, float depth)
{
    float2 uv = renderPixel * View.inverseViewportSize;
    float4 world = mul(float4(UvToNdc(uv), depth, 1.0), View.inverseViewProjection);  // homogeneous; w = 0 at infinity
    return ClipToUv(mul(world, View.unjitteredViewProjection)) - ClipToUv(mul(world, View.previousViewProjection));
}

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= (uint2)Constants.outputSize))
        return;

    Texture2D<float4> sceneColor = ResourceDescriptorHeap[Constants.sceneColorIndex];
    Texture2D<float> depthTexture = ResourceDescriptorHeap[Constants.depthIndex];
    Texture2D<float2> velocityTexture = ResourceDescriptorHeap[Constants.velocityIndex];
    Texture2D<float4> history = ResourceDescriptorHeap[Constants.historyIndex];
    RWTexture2D<float4> output = ResourceDescriptorHeap[Constants.outputUav];

    float2 uv = (id.xy + 0.5) / Constants.outputSize;

    // The output pixel in render-pixel units. A jittered sample at texel center c stands for the
    // unjittered position c - jitter, so the nearest sample is the texel containing position + jitter.
    float2 position = uv * View.viewportSize;
    int2 nearest = int2(floor(position + View.jitter));
    int2 maxTexel = int2(View.viewportSize) - 1;

    float3 current = 0.0;
    float totalWeight = 0.0;
    float maxWeight = 0.0;
    float3 moment1 = 0.0;
    float3 moment2 = 0.0;
    float closestDepth = 0.0;
    int2 closestTexel = clamp(nearest, 0, maxTexel);

    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            int2 texel = clamp(nearest + int2(x, y), 0, maxTexel);
            float3 color = CompressRange(sceneColor[texel].rgb);

            // Gaussian fit of Blackman-Harris over the distance from the output pixel.
            float2 offset = (texel + 0.5 - View.jitter) - position;
            float weight = exp(-2.29 * dot(offset, offset));
            current += color * weight;
            totalWeight += weight;
            maxWeight = max(maxWeight, weight);

            float3 ycocg = RgbToYCoCg(color);
            moment1 += ycocg;
            moment2 += ycocg * ycocg;

            // Reverse-Z: the closest surface has the largest depth; its motion moves the edge.
            float depth = depthTexture[texel];

            if (depth > closestDepth)
            {
                closestDepth = depth;
                closestTexel = texel;
            }
        }
    }

    current /= max(totalWeight, 1e-5);

    float2 velocity = closestDepth > 0.0 ? velocityTexture[closestTexel] : ReprojectCamera(position, 0.0);
    float2 previousUv = uv - velocity;

    if (Constants.reset || any(previousUv < 0.0) || any(previousUv > 1.0))
    {
        output[id.xy] = float4(ExpandRange(current), 1.0);
        return;
    }

    float3 mean = moment1 / 9.0;
    float3 sigma = sqrt(abs(moment2 / 9.0 - mean * mean));
    float3 historyColor = RgbToYCoCg(CompressRange(SampleHistory(history, previousUv)));
    historyColor = YCoCgToRgb(ClipToBox(historyColor, mean - ClipGamma * sigma, mean + ClipGamma * sigma));

    // Trust the current frame more when its nearest sample is close (upsampling) and when moving.
    float motionPixels = length(velocity * Constants.outputSize);
    float currentWeight = BaseCurrentWeight * maxWeight * (1.0 + saturate(motionPixels / 8.0));
    currentWeight = clamp(currentWeight, MinCurrentWeight, 0.5);

    float3 result = ExpandRange(lerp(historyColor, current, currentWeight));
    output[id.xy] = float4(any(isnan(result)) ? 0.0 : result, 1.0);
}
