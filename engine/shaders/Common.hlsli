#ifndef ATMOS_COMMON_HLSLI
#define ATMOS_COMMON_HLSLI

// Bindings of the engine-wide root signature (graphics/d3d12/BindlessRootSignature.h):
//   b0 root constants (declared per shader), b1 view constants, b2 pass constants,
//   s0-s4 static samplers. Textures/buffers come from ResourceDescriptorHeap[index].
// Matrices are row-major (-Zpr): mul(vector, matrix). Depth is reverse-Z (near = 1, far = 0).

static const float PI = 3.14159265359;

// Mirrors atmos::ViewConstants (graphics/ShaderInterop.h). Always the camera; `viewProjection`
// includes the TAA jitter, so it matches the depth buffer.
struct ViewConstants
{
    float4x4 view;
    float4x4 projection;
    float4x4 viewProjection;
    float4x4 inverseViewProjection;
    float4x4 unjitteredViewProjection;
    float4x4 previousViewProjection;  // unjittered, previous frame
    float3 cameraPosition;
    uint frameNumber;
    float2 viewportSize;              // internal (render) resolution
    float2 inverseViewportSize;
    float2 jitter;                    // render pixels
    float textureMipBias;
    uint flags;
};

// Mirrors atmos::ViewFlags.
static const uint ViewFlagSpecularAntiAliasing = 1u << 0;

ConstantBuffer<ViewConstants> View : register(b1);

SamplerState PointClamp : register(s0);
SamplerState LinearClamp : register(s1);
SamplerState LinearWrap : register(s2);
SamplerState AnisotropicWrap : register(s3);
SamplerComparisonState ShadowCompare : register(s4);

struct FullscreenVertex
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

// One oversized triangle covering the screen, placed on the reverse-Z far plane.
FullscreenVertex MakeFullscreenVertex(uint vertexId)
{
    FullscreenVertex output;
    output.uv = float2((vertexId << 1) & 2, vertexId & 2);
    output.position = float4(output.uv.x * 2.0 - 1.0, 1.0 - output.uv.y * 2.0, 0.0, 1.0);
    return output;
}

float2 UvToNdc(float2 uv)
{
    return float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
}

// World-space direction through a screen UV, unprojected from the near plane (depth 1).
float3 GetViewDirection(float2 uv)
{
    float4 nearPoint = mul(float4(UvToNdc(uv), 1.0, 1.0), View.inverseViewProjection);
    return normalize(nearPoint.xyz / nearPoint.w - View.cameraPosition);
}

float3 ReconstructWorldPosition(float2 uv, float deviceDepth)
{
    float4 position = mul(float4(UvToNdc(uv), deviceDepth, 1.0), View.inverseViewProjection);
    return position.xyz / position.w;
}

float GetViewDepth(float3 worldPosition)
{
    return mul(float4(worldPosition, 1.0), View.view).z;
}

float2 ClipToUv(float4 clipPosition)
{
    float2 ndc = clipPosition.xy / clipPosition.w;
    return float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
}

float Luminance(float3 color)
{
    return dot(color, float3(0.2126, 0.7152, 0.0722));
}

// View-space distance along the camera axis for a device depth (reverse-Z infinite: depth = near / z).
float GetLinearDepth(float deviceDepth)
{
    return View.projection._43 / max(deviceDepth, 1e-7);
}

// View-space position (+z forward, +y up) from a screen UV and device depth, using the jittered
// projection that produced the depth buffer.
float3 ReconstructViewPosition(float2 uv, float deviceDepth)
{
    float z = GetLinearDepth(deviceDepth);
    float2 ndc = UvToNdc(uv);
    return float3((ndc.x - View.projection._31) * z / View.projection._11,
                  (ndc.y - View.projection._32) * z / View.projection._22, z);
}

float3 WorldToViewDirection(float3 direction)
{
    return mul(direction, (float3x3)View.view);
}

float3 ViewToWorldDirection(float3 direction)
{
    return mul((float3x3)View.view, direction);  // the inverse of a rotation is its transpose
}

// Interleaved gradient noise (Jimenez 2014): cheap per-pixel noise that TAA resolves well.
float InterleavedGradientNoise(float2 pixel)
{
    return frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
}

// Same, but a different pattern every frame. It repeats every 64 frames, so only use it where a
// short history (TAA, contact shadows) averages it; long temporal filters would show the cycle as a
// slow pulse. Use RandomSequence there instead.
float InterleavedGradientNoise(float2 pixel, uint frame)
{
    return InterleavedGradientNoise(pixel + 5.588238 * (frame % 64));
}

// PCG hash (Jarzynski & Olano 2020): a good 32-bit hash for per-pixel seeds.
uint PcgHash(uint value)
{
    uint state = value * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

struct RandomSequence
{
    uint state;
};

RandomSequence MakeRandom(uint2 pixel, uint frame, uint stream)
{
    RandomSequence random;
    random.state = PcgHash(pixel.x ^ PcgHash(pixel.y ^ PcgHash(frame ^ PcgHash(stream))));
    return random;
}

float NextRandom(inout RandomSequence random)
{
    random.state = PcgHash(random.state);
    return (random.state >> 8) * (1.0 / 16777216.0);
}

float2 NextRandom2(inout RandomSequence random)
{
    float x = NextRandom(random);
    return float2(x, NextRandom(random));
}

#endif
