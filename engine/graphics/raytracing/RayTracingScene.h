#pragma once

#include "graphics/d3d12/Buffer.h"
#include "graphics/d3d12/FrameStructuredBuffer.h"
#include "graphics/d3d12/GraphicsConfig.h"
#include "graphics/rendergraph/RenderGraph.h"

#include <array>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace atmos
{
    class GpuScene;
    class GraphicsDevice;
    class Mesh;

    // Bindless indices every ray-tracing shader needs to find and shade a hit. Mirrors
    // RayTracingSceneIndices in shaders/RayTracing/RayTracingCommon.hlsli.
    struct RayTracingSceneIndices
    {
        uint32_t tlas;       // RaytracingAccelerationStructure SRV
        uint32_t draws;      // StructuredBuffer<DrawData>
        uint32_t geometry;   // StructuredBuffer<GeometryData>
        uint32_t materials;  // StructuredBuffer<MaterialData>
    };

    struct RayTracingSceneStats
    {
        uint32_t blasCount = 0;
        uint32_t instances = 0;
        uint64_t blasBytes = 0;          // current, after compaction where it finished
        uint64_t blasBytesUncompacted = 0;  // what the same BLASes took before compaction
        uint64_t tlasBytes = 0;
    };

    // Acceleration structures for inline ray queries:
    //  - one BLAS per Mesh (one geometry per submesh), built the first frame the mesh is drawn and
    //    compacted a few frames later, once the GPU has reported the compacted size
    //  - one TLAS per frame from GpuScene's instances; InstanceID() is the instance's first draw, so a
    //    hit's DrawData is draws[InstanceID() + GeometryIndex()]
    // BLASes are keyed by Mesh::GetId() and dropped once their mesh has not been drawn for a while.
    class RayTracingScene
    {
    public:
        static constexpr uint32_t MaxInstances = 8192;

        explicit RayTracingScene(GraphicsDevice& device);

        // CPU work for this frame: BLAS builds and compactions to record, TLAS instance descs.
        void Prepare(uint32_t frameIndex, const GpuScene& gpuScene);

        // Adds the build pass (BLAS builds, compactions, TLAS) and returns the TLAS.
        RGBuffer AddToGraph(RenderGraph& graph);

        RayTracingSceneIndices GetIndices(const RGContext& context, RGBuffer tlas, const GpuScene& gpuScene) const;
        const RayTracingSceneStats& GetStats() const { return stats_; }

    private:
        struct BlasEntry
        {
            Buffer blas;
            uint64_t uncompactedBytes = 0;
            uint64_t lastUsedFrame = 0;
            bool compacted = false;
            bool compactionRequested = false;
        };

        // A BLAS to build this frame, with its geometry descs kept alive until the pass records.
        struct PendingBuild
        {
            uint64_t meshId;
            std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> geometry;
            uint64_t scratchOffset;
            uint32_t postbuildSlot;
        };

        struct PendingCompaction
        {
            uint64_t meshId;
            Buffer destination;
        };

        BlasEntry* EnsureBlas(const Mesh& mesh, const GpuScene& gpuScene, uint32_t firstDraw);
        void ReadCompactedSizes(uint32_t frameIndex);
        void EnsureBuffer(Buffer& buffer, uint64_t size, BufferUsage usage, const wchar_t* name);
        void RecordBuilds(CommandContext& commands);

        static constexpr uint32_t MaxBuildsPerFrame = 256;
        static constexpr uint64_t EvictAfterFrames = 600;

        GraphicsDevice& device_;
        std::unordered_map<uint64_t, BlasEntry> blases_;
        FrameStructuredBuffer<D3D12_RAYTRACING_INSTANCE_DESC> instanceDescs_;
        Buffer tlas_;
        Buffer scratch_;
        Buffer postbuildInfo_;  // compacted sizes written by this frame's builds
        std::array<Buffer, GraphicsConfig::FramesInFlight> readback_;
        std::array<std::vector<std::pair<uint64_t, uint32_t>>, GraphicsConfig::FramesInFlight> readbackSlots_;

        std::vector<PendingBuild> builds_;
        std::vector<PendingCompaction> compactions_;
        uint32_t instanceCount_ = 0;
        uint64_t tlasScratchOffset_ = 0;
        uint32_t frameIndex_ = 0;
        uint64_t frameNumber_ = 0;
        RayTracingSceneStats stats_;
    };
}
