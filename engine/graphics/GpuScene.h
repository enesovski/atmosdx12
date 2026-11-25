#pragma once

#include "graphics/Material.h"
#include "graphics/d3d12/FrameStructuredBuffer.h"

#include <DirectXCollision.h>
#include <DirectXMath.h>

#include <array>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

namespace atmos
{
    class CommandContext;
    class Frustum;
    class GraphicsDevice;
    class Mesh;
    struct RenderScene;

    // Mirrors DrawData in shaders/Scene/SceneData.hlsli. One entry per (instance, submesh).
    struct DrawData
    {
        DirectX::XMFLOAT4X4 world;
        DirectX::XMFLOAT4X4 normalMatrix;   // inverse-transpose of world
        DirectX::XMFLOAT4X4 previousWorld;  // previous frame's world, for motion vectors
        uint32_t materialIndex;
        uint32_t padding[3];
    };

    static_assert(sizeof(DrawData) == 208);

    // Bits of RayGeometryData::flags; mirrored in shaders/RayTracing/RayTracingCommon.hlsli.
    namespace RayGeometryFlags
    {
        inline constexpr uint32_t Masked = 1u << 0;       // alpha-tested in the ray query
        inline constexpr uint32_t Transparent = 1u << 1;  // blended: invisible to rays for now
        inline constexpr uint32_t DoubleSided = 1u << 2;
    }

    // What hit shading needs besides DrawData, one per draw. Mirrors GeometryData in
    // shaders/RayTracing/RayTracingCommon.hlsli.
    struct RayGeometryData
    {
        uint32_t positionBufferIndex;
        uint32_t attributeBufferIndex;
        uint32_t indexBufferIndex;
        uint32_t indexOffset;  // first index of the submesh
        uint32_t flags;        // RayGeometryFlags
        uint32_t padding[3];
    };

    static_assert(sizeof(RayGeometryData) == 32);

    // A mesh instance as the TLAS sees it: its draws are firstDraw + submesh index.
    struct RayInstance
    {
        const Mesh* mesh;
        uint32_t firstDraw;
        DirectX::XMFLOAT4X4 world;
    };

    // Mirrors MeshRootConstants in shaders/Scene/SceneData.hlsli.
    struct MeshRootConstants
    {
        uint32_t drawIndex;
        uint32_t drawBufferIndex;
        uint32_t materialBufferIndex;
        uint32_t positionBufferIndex;
        uint32_t attributeBufferIndex;
        uint32_t viewBufferIndex;
        uint32_t viewIndex;
    };

    // Draws grouped by pipeline state. The first DepthBucketCount write depth and cast shadows.
    enum class DrawBucket : uint32_t
    {
        Opaque,
        OpaqueDoubleSided,
        Masked,
        MaskedDoubleSided,
        Transparent,
        Count,
    };

    inline constexpr uint32_t DepthBucketCount = 4;

    // Visible draws of one view, as indices into the frame's DrawData.
    struct DrawList
    {
        std::array<std::vector<uint32_t>, static_cast<size_t>(DrawBucket::Count)> buckets;

        void Clear();
        uint32_t GetDrawCount() const;
        const std::vector<uint32_t>& operator[](DrawBucket bucket) const { return buckets[static_cast<size_t>(bucket)]; }
    };

    struct GpuSceneStats
    {
        uint32_t instances = 0;
        uint32_t draws = 0;
        uint32_t materials = 0;
    };

    // The renderer's per-frame copy of the scene: DrawData and materials for every submesh,
    // written once per frame and shared by all views. Each view culls its own DrawList.
    class GpuScene
    {
    public:
        static constexpr uint32_t MaxDraws = 16384;
        static constexpr uint32_t MaxMaterials = 4096;

        explicit GpuScene(GraphicsDevice& device);

        // frameIndex: the FrameScheduler slot whose fence guards the written buffers.
        // `resetHistory` forgets the previous transforms (camera cut), so nothing reports motion.
        void Update(uint32_t frameIndex, const RenderScene& scene, bool resetHistory = false);

        void Cull(const Frustum& frustum, DrawList& out, bool includeTransparent) const;

        // Draws of the given entities (sorted ids) inside the frustum, transparent ones included.
        void CullEntities(const Frustum& frustum, std::span<const uint32_t> sortedEntities, DrawList& out) const;
        void SortTransparentBackToFront(DrawList& list, const DirectX::XMFLOAT3& eye) const;

        // The caller sets the pipeline.
        void RecordDraws(CommandContext& commands, const DrawList& list, DrawBucket bucket, uint32_t viewBufferIndex,
                         uint32_t viewIndex) const;

        uint32_t GetMaterialBufferIndex() const { return materials_.GetSrvIndex(frameIndex_); }
        uint32_t GetDrawBufferIndex() const { return drawData_.GetSrvIndex(frameIndex_); }
        uint32_t GetGeometryBufferIndex() const { return geometry_.GetSrvIndex(frameIndex_); }

        // Instances whose every submesh has a draw (the TLAS needs GeometryIndex() == submesh).
        std::span<const RayInstance> GetRayInstances() const { return rayInstances_; }
        uint32_t GetGeometryFlags(uint32_t drawIndex) const { return geometryFlags_[drawIndex]; }

        // World bounds of every opaque and masked draw; empty (zero extents) without any.
        const DirectX::BoundingBox& GetSceneBounds() const { return sceneBounds_; }
        const GpuSceneStats& GetStats() const { return stats_; }

    private:
        struct DrawRecord
        {
            const Mesh* mesh;
            uint32_t submeshIndex;
            DrawBucket bucket;
            uint32_t entity;
            DirectX::BoundingBox worldBounds;
        };

        uint32_t GetMaterialSlot(const Material& material);

        FrameStructuredBuffer<DrawData> drawData_;
        FrameStructuredBuffer<MaterialGpuData> materials_;
        FrameStructuredBuffer<RayGeometryData> geometry_;
        std::vector<DrawRecord> draws_;
        std::vector<uint32_t> geometryFlags_;
        std::vector<RayInstance> rayInstances_;
        DirectX::BoundingBox sceneBounds_{ {}, { 0.0f, 0.0f, 0.0f } };
        std::unordered_map<const Material*, uint32_t> materialSlots_;

        // World matrices by instance key (entity, instance within the entity), this and the previous frame.
        std::unordered_map<uint64_t, DirectX::XMFLOAT4X4> previousWorlds_;
        std::unordered_map<uint64_t, DirectX::XMFLOAT4X4> currentWorlds_;
        GpuSceneStats stats_;
        uint32_t frameIndex_ = 0;
        bool overflowReported_ = false;
    };
}
