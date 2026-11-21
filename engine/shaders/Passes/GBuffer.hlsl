#include "Scene/GBuffer.hlsli"
#include "Scene/MaterialSurface.hlsli"

// Writes material properties for deferred lighting, emissive into scene color, and motion vectors.
// Depth comes from the prepass (EQUAL test), so masked materials need no alpha test here.

struct GBufferVertex
{
    MeshVertex mesh;
    float4 currentClip : CURRENT_CLIP;    // unjittered
    float4 previousClip : PREVIOUS_CLIP;  // unjittered, previous transforms and camera
};

struct GBufferPixel
{
    GBufferOutput gbuffer;
    float2 velocity : SV_Target4;
};

GBufferVertex VSMain(uint vertexId : SV_VertexID)
{
    DrawData draw = LoadDrawData();
    float3 localPosition = LoadPosition(vertexId);

    GBufferVertex output;
    output.mesh = ProcessMeshVertex(vertexId);
    output.currentClip = mul(mul(float4(localPosition, 1.0), draw.world), View.unjitteredViewProjection);
    output.previousClip = mul(mul(float4(localPosition, 1.0), draw.previousWorld), View.previousViewProjection);
    return output;
}

GBufferPixel PSMain(GBufferVertex input, bool isFrontFace : SV_IsFrontFace)
{
    MaterialSurface material = EvaluateMaterial(input.mesh, isFrontFace);

    GBufferData data;
    data.baseColor = material.baseColor;
    data.occlusion = material.occlusion;
    data.normal = material.normal;
    data.metallic = material.metallic;
    data.roughness = material.roughness;
    data.shadingModel = ShadingModelDefaultLit;

    GBufferPixel output;
    output.gbuffer = EncodeGBuffer(data, material.emissive);

    // Screen-space motion in UV units: where this surface is now minus where it was.
    output.velocity = ClipToUv(input.currentClip) - ClipToUv(input.previousClip);
    return output;
}
