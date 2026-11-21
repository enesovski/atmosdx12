#include "PostProcess/ColorGrading.hlsli"

// The last HDR step: bloom, exposure, white balance, grading and the display transform, then sRGB
// encoding with dither. The input may be smaller than the output (screen percentage without TAA), so
// it is sampled bilinearly.

// Mirrors TonemapConstants in postprocess/TonemapPass.cpp.
struct TonemapConstants
{
    float4 whiteBalance[3];  // rows of a linear-RGB 3x3 matrix
    uint hdrIndex;
    uint bloomIndex;
    uint exposureIndex;      // auto-exposure state buffer; [1] is the exposure multiplier
    uint tonemapper;
    float bloomIntensity;
    float saturation;
    float contrast;
    uint mode;               // TonemapMode*
    uint bloomEnabled;
    uint frameNumber;
    float2 padding;
};

ConstantBuffer<TonemapConstants> Constants : register(b2);

// Mirrors TonemapMode in postprocess/TonemapPass.h.
static const uint TonemapModeDisplay = 0;
static const uint TonemapModePassthrough = 1;  // debug views show raw values
static const uint TonemapModeExposure = 2;     // luminance in stops around middle grey

FullscreenVertex VSMain(uint vertexId : SV_VertexID)
{
    return MakeFullscreenVertex(vertexId);
}

// -4 stops (blue) through middle grey (green) to +4 stops (red).
float3 ExposureHeatMap(float luminance)
{
    float stops = log2(max(luminance, 1e-6) / 0.18);
    float t = saturate(stops / 8.0 + 0.5);
    float3 cold = float3(0.1, 0.25, 1.0);
    float3 neutral = float3(0.2, 0.85, 0.3);
    float3 hot = float3(1.0, 0.2, 0.1);
    return t < 0.5 ? lerp(cold, neutral, t * 2.0) : lerp(neutral, hot, t * 2.0 - 1.0);
}

float4 PSMain(FullscreenVertex input) : SV_Target
{
    Texture2D<float4> hdrTexture = ResourceDescriptorHeap[Constants.hdrIndex];
    float3 color = hdrTexture.SampleLevel(LinearClamp, input.uv, 0).rgb;

    if (Constants.mode == TonemapModePassthrough)
        return float4(LinearToSRGB(saturate(color)), 1.0);

    if (Constants.bloomEnabled)
    {
        Texture2D<float4> bloom = ResourceDescriptorHeap[Constants.bloomIndex];
        color = lerp(color, bloom.SampleLevel(LinearClamp, input.uv, 0).rgb, Constants.bloomIntensity);
    }

    ByteAddressBuffer exposure = ResourceDescriptorHeap[Constants.exposureIndex];
    color *= asfloat(exposure.Load(4));

    if (Constants.mode == TonemapModeExposure)
        return float4(LinearToSRGB(ExposureHeatMap(Luminance(color)) * 0.8), 1.0);

    color = float3(dot(Constants.whiteBalance[0].xyz, color), dot(Constants.whiteBalance[1].xyz, color),
                   dot(Constants.whiteBalance[2].xyz, color));
    color = GradeColor(color, Constants.contrast, Constants.saturation);
    color = Constants.tonemapper == TonemapperAces ? TonemapAces(color)
                                                   : TonemapAgX(color, Constants.tonemapper == TonemapperAgXPunchy);

    // Half an 8-bit step of noise hides banding in skies and soft gradients.
    float dither = (InterleavedGradientNoise(input.position.xy, Constants.frameNumber) - 0.5) / 255.0;
    return float4(LinearToSRGB(color) + dither, 1.0);
}
