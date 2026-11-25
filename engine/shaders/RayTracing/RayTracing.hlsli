#ifndef ATMOS_RAY_TRACING_HLSLI
#define ATMOS_RAY_TRACING_HLSLI

#include "Common.hlsli"
#include "Scene/SceneTypes.hlsli"

// Inline ray queries against the scene TLAS (graphics/raytracing/RayTracingScene.h), and the hit's
// surface rebuilt from the same bindless vertex and material data the raster passes use.

// Mirrors RayTracingSceneIndices in graphics/raytracing/RayTracingScene.h.
struct RayTracingSceneIndices
{
    uint tlas;
    uint draws;
    uint geometry;
    uint materials;
};

// Mirrors RayGeometryData in graphics/GpuScene.h.
struct GeometryData
{
    uint positionBufferIndex;
    uint attributeBufferIndex;
    uint indexBufferIndex;
    uint indexOffset;
    uint flags;
    uint3 padding;
};

// Mirrors RayGeometryFlags in graphics/GpuScene.h.
static const uint GeometryFlagMasked = 1u << 0;
static const uint GeometryFlagTransparent = 1u << 1;
static const uint GeometryFlagDoubleSided = 1u << 2;

// --- Random numbers ---------------------------------------------------------------------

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

// --- Scene data ---------------------------------------------------------------------------

DrawData LoadHitDraw(RayTracingSceneIndices scene, uint drawIndex)
{
    StructuredBuffer<DrawData> draws = ResourceDescriptorHeap[scene.draws];
    return draws[drawIndex];
}

GeometryData LoadHitGeometry(RayTracingSceneIndices scene, uint drawIndex)
{
    StructuredBuffer<GeometryData> geometry = ResourceDescriptorHeap[scene.geometry];
    return geometry[drawIndex];
}

MaterialData LoadHitMaterial(RayTracingSceneIndices scene, uint materialIndex)
{
    StructuredBuffer<MaterialData> materials = ResourceDescriptorHeap[scene.materials];
    return materials[materialIndex];
}

uint3 LoadTriangleIndices(GeometryData geometry, uint primitiveIndex)
{
    ByteAddressBuffer indices = ResourceDescriptorHeap[geometry.indexBufferIndex];
    return indices.Load3((geometry.indexOffset + primitiveIndex * 3) * 4);
}

float2 InterpolateUv(GeometryData geometry, uint3 triangleIndices, float2 barycentrics)
{
    float3 weights = float3(1.0 - barycentrics.x - barycentrics.y, barycentrics);
    return LoadAttributesFrom(geometry.attributeBufferIndex, triangleIndices.x).uv * weights.x +
           LoadAttributesFrom(geometry.attributeBufferIndex, triangleIndices.y).uv * weights.y +
           LoadAttributesFrom(geometry.attributeBufferIndex, triangleIndices.z).uv * weights.z;
}

// --- Ray queries --------------------------------------------------------------------------

// Masked candidates pass where the base color's alpha reaches the cutoff; blended ones never do
// (rays see through them for now). A coarse mip is enough for the test and much cheaper.
bool AcceptCandidate(RayTracingSceneIndices scene, uint drawIndex, uint primitiveIndex, float2 barycentrics)
{
    GeometryData geometry = LoadHitGeometry(scene, drawIndex);

    if (geometry.flags & GeometryFlagTransparent)
        return false;

    if (!(geometry.flags & GeometryFlagMasked))
        return true;

    MaterialData material = LoadHitMaterial(scene, LoadHitDraw(scene, drawIndex).materialIndex);
    float2 uv = InterpolateUv(geometry, LoadTriangleIndices(geometry, primitiveIndex), barycentrics);
    Texture2D<float4> baseColor = ResourceDescriptorHeap[material.baseColorTexture];
    float alpha = material.baseColorFactor.a * baseColor.SampleLevel(LinearWrap, uv, 1.0).a;
    return alpha >= material.alphaCutoff;
}

struct RayHit
{
    bool hit;
    float distance;
    uint drawIndex;
    uint primitiveIndex;
    float2 barycentrics;
};

RayHit TraceClosest(RayTracingSceneIndices scene, RayDesc ray)
{
    RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[scene.tlas];
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFF, ray);

    while (query.Proceed())
    {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            AcceptCandidate(scene, query.CandidateInstanceID() + query.CandidateGeometryIndex(),
                            query.CandidatePrimitiveIndex(), query.CandidateTriangleBarycentrics()))
        {
            query.CommitNonOpaqueTriangleHit();
        }
    }

    RayHit result;
    result.hit = query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
    result.distance = result.hit ? query.CommittedRayT() : ray.TMax;
    result.drawIndex = query.CommittedInstanceID() + query.CommittedGeometryIndex();
    result.primitiveIndex = query.CommittedPrimitiveIndex();
    result.barycentrics = query.CommittedTriangleBarycentrics();
    return result;
}

// 1 if nothing blocks the ray, else 0. Stops at the first accepted hit.
float TraceVisibility(RayTracingSceneIndices scene, RayDesc ray)
{
    RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[scene.tlas];
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    query.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFF, ray);

    while (query.Proceed())
    {
        if (AcceptCandidate(scene, query.CandidateInstanceID() + query.CandidateGeometryIndex(),
                            query.CandidatePrimitiveIndex(), query.CandidateTriangleBarycentrics()))
        {
            query.CommitNonOpaqueTriangleHit();
        }
    }

    return query.CommittedStatus() == COMMITTED_NOTHING ? 1.0 : 0.0;
}

RayDesc MakeRay(float3 origin, float3 direction, float tMax)
{
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = 0.0;
    ray.TMax = tMax;
    return ray;
}

// Moves a ray origin off its surface along the geometric normal, by an amount that grows with the
// position's magnitude so it stays above float rounding (after Wachter & Binder 2019).
float3 OffsetRayOrigin(float3 position, float3 normal)
{
    float scale = 1e-3 + max(abs(position.x), max(abs(position.y), abs(position.z))) * 1e-5;
    return position + normal * scale;
}

// --- Hit surfaces -------------------------------------------------------------------------

// Everything shading needs at a ray hit (world space).
struct HitSurface
{
    float3 position;
    float3 geometricNormal;  // faces the ray
    float3 normal;           // shading normal (normal-mapped), faces the ray
    bool frontFace;          // the ray hit the side the vertex normals face
    float3 baseColor;
    float metallic;
    float roughness;
    float occlusion;
    float3 emissive;
};

// Ray-cone texture LOD (Akenine-Moller et al. 2021): the cone's footprint at the hit over the
// triangle's texel density. `lodBase` holds everything except the texture's own size.
float SampleLod(Texture2D<float4> texture, float lodBase)
{
    uint width, height;
    texture.GetDimensions(width, height);
    return lodBase + 0.5 * log2(float(width * height));
}

float4 SampleHitTexture(uint textureIndex, float2 uv, float lodBase)
{
    Texture2D<float4> texture = ResourceDescriptorHeap[textureIndex];
    return texture.SampleLevel(LinearWrap, uv, max(SampleLod(texture, lodBase), 0.0));
}

// `coneWidth` is the ray cone's width (meters) at the hit.
HitSurface LoadHitSurface(RayTracingSceneIndices scene, RayHit hit, float3 rayDirection, float coneWidth)
{
    DrawData draw = LoadHitDraw(scene, hit.drawIndex);
    GeometryData geometry = LoadHitGeometry(scene, hit.drawIndex);
    MaterialData material = LoadHitMaterial(scene, draw.materialIndex);
    uint3 indices = LoadTriangleIndices(geometry, hit.primitiveIndex);
    float3 weights = float3(1.0 - hit.barycentrics.x - hit.barycentrics.y, hit.barycentrics);

    float3 p0 = mul(float4(LoadPositionFrom(geometry.positionBufferIndex, indices.x), 1.0), draw.world).xyz;
    float3 p1 = mul(float4(LoadPositionFrom(geometry.positionBufferIndex, indices.y), 1.0), draw.world).xyz;
    float3 p2 = mul(float4(LoadPositionFrom(geometry.positionBufferIndex, indices.z), 1.0), draw.world).xyz;
    VertexAttributes a0 = LoadAttributesFrom(geometry.attributeBufferIndex, indices.x);
    VertexAttributes a1 = LoadAttributesFrom(geometry.attributeBufferIndex, indices.y);
    VertexAttributes a2 = LoadAttributesFrom(geometry.attributeBufferIndex, indices.z);

    float3 normal = normalize(mul(float4(a0.normal * weights.x + a1.normal * weights.y + a2.normal * weights.z, 0.0),
                                  draw.normalMatrix).xyz);
    float4 tangent = a0.tangent * weights.x + a1.tangent * weights.y + a2.tangent * weights.z;
    float2 uv = a0.uv * weights.x + a1.uv * weights.y + a2.uv * weights.z;

    float3 geometricNormal = cross(p1 - p0, p2 - p0);
    float worldArea = length(geometricNormal);
    geometricNormal /= max(worldArea, 1e-12);

    // Both faces shade as if facing the ray: double-sided materials by definition, and closed meshes
    // seen from inside are rare enough that flipping beats black.
    if (dot(geometricNormal, rayDirection) > 0.0)
        geometricNormal = -geometricNormal;

    bool backFace = dot(normal, rayDirection) > 0.0;
    bool doubleSided = (geometry.flags & GeometryFlagDoubleSided) != 0;

    if (backFace)
        normal = -normal;

    float2 uvEdge1 = a1.uv - a0.uv;
    float2 uvEdge2 = a2.uv - a0.uv;
    float uvArea = abs(uvEdge1.x * uvEdge2.y - uvEdge1.y * uvEdge2.x);
    float cosine = max(abs(dot(geometricNormal, rayDirection)), 0.05);
    float lodBase = 0.5 * log2(max(uvArea, 1e-12) / max(worldArea, 1e-12)) + log2(max(coneWidth, 1e-6) / cosine);

    // Tangent-space normal map, built in world space like Scene/MaterialSurface.hlsli.
    float3 worldTangent = mul(float4(tangent.xyz, 0.0), draw.world).xyz;
    worldTangent = normalize(worldTangent - normal * dot(normal, worldTangent) + 1e-6);
    float3 bitangent = cross(normal, worldTangent) * (backFace ? -tangent.w : tangent.w);

    if (backFace)
        worldTangent = -worldTangent;

    float2 xy = SampleHitTexture(material.normalTexture, uv, lodBase).xy * 2.0 - 1.0;
    float z = sqrt(saturate(1.0 - dot(xy, xy)));
    float3 shadingNormal = normalize(worldTangent * xy.x + bitangent * xy.y + normal * z);

    float4 baseColor = material.baseColorFactor * SampleHitTexture(material.baseColorTexture, uv, lodBase);
    float4 metallicRoughness = SampleHitTexture(material.metallicRoughnessTexture, uv, lodBase);

    HitSurface surface;
    surface.position = p0 * weights.x + p1 * weights.y + p2 * weights.z;
    surface.geometricNormal = geometricNormal;
    surface.frontFace = !backFace || doubleSided;
    surface.normal = dot(shadingNormal, -rayDirection) > 0.0 ? shadingNormal : normal;
    surface.baseColor = baseColor.rgb;
    surface.metallic = saturate(material.metallicFactor * metallicRoughness.b);
    surface.roughness = saturate(material.roughnessFactor * metallicRoughness.g);
    surface.occlusion = SampleHitTexture(material.occlusionTexture, uv, lodBase).r;
    surface.emissive = material.emissiveFactor * SampleHitTexture(material.emissiveTexture, uv, lodBase).rgb;
    return surface;
}

// Visible distinct color per draw, for the Ray Tracing Instances view.
float3 HashColor(uint value)
{
    uint hash = PcgHash(value);
    return float3(hash & 0xFF, (hash >> 8) & 0xFF, (hash >> 16) & 0xFF) / 255.0 * 0.8 + 0.2;
}

#endif
