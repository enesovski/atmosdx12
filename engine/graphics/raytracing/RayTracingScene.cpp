#include "graphics/raytracing/RayTracingScene.h"
#include "graphics/GpuScene.h"
#include "graphics/Mesh.h"
#include "graphics/d3d12/CommandContext.h"
#include "graphics/d3d12/GraphicsDevice.h"
#include "core/Log.h"
#include "core/StringUtils.h"

#include <algorithm>
#include <cstring>
#include <format>

namespace atmos
{
    namespace
    {
        constexpr uint64_t Alignment = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT;
        constexpr uint64_t PostbuildStride = sizeof(D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE_DESC);

        uint64_t AlignUp(uint64_t value, uint64_t alignment)
        {
            return (value + alignment - 1) / alignment * alignment;
        }

        // Row-vector world matrix -> the 3x4 column-vector object-to-world transform DXR expects.
        void WriteTransform(const DirectX::XMFLOAT4X4& world, FLOAT (&transform)[3][4])
        {
            for (int row = 0; row < 3; ++row)
            {
                for (int column = 0; column < 4; ++column)
                    transform[row][column] = world.m[column][row];
            }
        }
    }

    RayTracingScene::RayTracingScene(GraphicsDevice& device)
        : device_(device), instanceDescs_(device, MaxInstances, L"TLAS Instances")
    {
        postbuildInfo_ = Buffer(device, { .size = MaxBuildsPerFrame * PostbuildStride,
                                          .usage = BufferUsage::UnorderedAccess,
                                          .debugName = L"BLAS Postbuild Info" });

        for (uint32_t i = 0; i < GraphicsConfig::FramesInFlight; ++i)
        {
            readback_[i] = Buffer(device, { .size = MaxBuildsPerFrame * PostbuildStride,
                                            .usage = BufferUsage::None,
                                            .memory = BufferMemory::Readback,
                                            .debugName = std::format(L"BLAS Postbuild Readback {}", i) });
        }
    }

    void RayTracingScene::EnsureBuffer(Buffer& buffer, uint64_t size, BufferUsage usage, const wchar_t* name)
    {
        if (buffer.IsValid() && buffer.GetSize() >= size)
            return;

        // Headroom, so a growing scene does not reallocate every frame.
        buffer = Buffer(device_, { .size = AlignUp(size + size / 2, Alignment), .usage = usage, .debugName = name });
    }

    // Sizes reported by builds FramesInFlight frames ago; this slot's fence has passed, so they are valid.
    void RayTracingScene::ReadCompactedSizes(uint32_t frameIndex)
    {
        const auto* sizes = reinterpret_cast<const uint64_t*>(readback_[frameIndex].GetMappedData());

        for (const auto& [meshId, slot] : readbackSlots_[frameIndex])
        {
            const auto found = blases_.find(meshId);

            if (found == blases_.end() || found->second.compacted || found->second.compactionRequested)
                continue;

            const uint64_t compactedSize = sizes[slot];

            if (compactedSize == 0 || compactedSize >= found->second.blas.GetSize())
            {
                found->second.compacted = true;  // nothing to gain
                continue;
            }

            found->second.compactionRequested = true;
            compactions_.push_back({ meshId, Buffer(device_, { .size = AlignUp(compactedSize, Alignment),
                                                              .usage = BufferUsage::AccelerationStructure,
                                                              .debugName = L"BLAS (compacted)" }) });
        }

        readbackSlots_[frameIndex].clear();
    }

    RayTracingScene::BlasEntry* RayTracingScene::EnsureBlas(const Mesh& mesh, const GpuScene& gpuScene, uint32_t firstDraw)
    {
        if (const auto found = blases_.find(mesh.GetId()); found != blases_.end())
            return &found->second;

        if (builds_.size() >= MaxBuildsPerFrame)
            return nullptr;  // over this frame's build budget; it builds next frame

        BlasEntry& blas = blases_[mesh.GetId()];

        PendingBuild& build = builds_.emplace_back();
        build.meshId = mesh.GetId();
        build.postbuildSlot = static_cast<uint32_t>(builds_.size() - 1);

        const std::span<const Submesh> submeshes = mesh.GetSubmeshes();
        const Buffer& positions = mesh.GetPositionBuffer();
        const Buffer& indices = mesh.GetIndexBuffer();

        for (uint32_t s = 0; s < submeshes.size(); ++s)
        {
            // Masked and blended submeshes need the candidate loop in the ray query.
            const uint32_t flags = gpuScene.GetGeometryFlags(firstDraw + s);
            const bool opaque = (flags & (RayGeometryFlags::Masked | RayGeometryFlags::Transparent)) == 0;

            D3D12_RAYTRACING_GEOMETRY_DESC& desc = build.geometry.emplace_back();
            desc.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
            desc.Flags = opaque ? D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE : D3D12_RAYTRACING_GEOMETRY_FLAG_NONE;
            desc.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT;
            desc.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
            desc.Triangles.IndexCount = submeshes[s].indexCount;
            desc.Triangles.VertexCount = static_cast<UINT>(positions.GetSize() / sizeof(DirectX::XMFLOAT3));
            desc.Triangles.IndexBuffer = indices.GetGpuAddress() + submeshes[s].indexOffset * sizeof(uint32_t);
            desc.Triangles.VertexBuffer = { positions.GetGpuAddress(), sizeof(DirectX::XMFLOAT3) };
        }

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
        inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE |
                       D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION;
        inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        inputs.NumDescs = static_cast<UINT>(build.geometry.size());
        inputs.pGeometryDescs = build.geometry.data();

        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild{};
        device_.GetDevice5()->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &prebuild);

        blas.blas = Buffer(device_, { .size = AlignUp(prebuild.ResultDataMaxSizeInBytes, Alignment),
                                      .usage = BufferUsage::AccelerationStructure,
                                      .debugName = std::format(L"BLAS {}", ToWide(mesh.GetName())) });
        blas.uncompactedBytes = blas.blas.GetSize();
        build.scratchOffset = tlasScratchOffset_;
        tlasScratchOffset_ += AlignUp(prebuild.ScratchDataSizeInBytes, Alignment);
        return &blas;
    }

    void RayTracingScene::Prepare(uint32_t frameIndex, const GpuScene& gpuScene)
    {
        frameIndex_ = frameIndex;
        ++frameNumber_;
        builds_.clear();
        tlasScratchOffset_ = 0;  // BLAS scratch regions first, the TLAS region after them

        ReadCompactedSizes(frameIndex);

        // Compacted copies replace their source now, so this frame's TLAS points at them; the source
        // stays alive in the pending compaction until the copy is recorded.
        for (PendingCompaction& compaction : compactions_)
        {
            BlasEntry& entry = blases_.at(compaction.meshId);
            log::Info("Ray tracing: compacting a BLAS from {:.1f} to {:.1f} MB", entry.blas.GetSize() / 1048576.0,
                      compaction.destination.GetSize() / 1048576.0);
            std::swap(entry.blas, compaction.destination);
            entry.compacted = true;
        }

        D3D12_RAYTRACING_INSTANCE_DESC* descs = instanceDescs_.GetMappedData(frameIndex);
        instanceCount_ = 0;

        for (const RayInstance& instance : gpuScene.GetRayInstances())
        {
            if (instanceCount_ == MaxInstances)
                break;

            BlasEntry* blas = EnsureBlas(*instance.mesh, gpuScene, instance.firstDraw);

            if (!blas)
                continue;

            blas->lastUsedFrame = frameNumber_;

            D3D12_RAYTRACING_INSTANCE_DESC& desc = descs[instanceCount_++];
            std::memset(&desc, 0, sizeof(desc));
            WriteTransform(instance.world, desc.Transform);
            desc.InstanceID = instance.firstDraw;
            desc.InstanceMask = 0xFF;
            desc.AccelerationStructure = blas->blas.GetGpuAddress();
        }

        // Drop BLASes whose mesh is gone (or has not been drawn for a while).
        std::erase_if(blases_, [&](const auto& item) {
            const BlasEntry& entry = item.second;
            const bool pending = std::ranges::any_of(builds_, [&](const PendingBuild& b) { return b.meshId == item.first; });
            return !pending && !entry.compactionRequested && frameNumber_ - entry.lastUsedFrame > EvictAfterFrames;
        });

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
        inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        inputs.NumDescs = std::max(instanceCount_, 1u);

        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild{};
        device_.GetDevice5()->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &prebuild);

        EnsureBuffer(tlas_, prebuild.ResultDataMaxSizeInBytes, BufferUsage::AccelerationStructure, L"TLAS");
        EnsureBuffer(scratch_, tlasScratchOffset_ + prebuild.ScratchDataSizeInBytes, BufferUsage::UnorderedAccess,
                     L"Acceleration Structure Scratch");

        stats_ = { .blasCount = static_cast<uint32_t>(blases_.size()), .instances = instanceCount_,
                   .tlasBytes = tlas_.GetSize() };

        for (const auto& [id, entry] : blases_)
        {
            stats_.blasBytes += entry.blas.GetSize();
            stats_.blasBytesUncompacted += entry.uncompactedBytes;
        }

        if (!builds_.empty())
            log::Info("Ray tracing: building {} BLAS ({} total)", builds_.size(), blases_.size());
    }

    void RayTracingScene::RecordBuilds(CommandContext& commands)
    {
        ID3D12GraphicsCommandList4* list = commands.GetCommandList4();

        commands.MarkDecayedToCommon(scratch_);
        commands.Transition(scratch_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        if (!builds_.empty())
        {
            commands.MarkDecayedToCommon(postbuildInfo_);
            commands.Transition(postbuildInfo_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            commands.FlushBarriers();

            for (const PendingBuild& build : builds_)
            {
                D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc{};
                desc.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
                desc.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE |
                                    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION;
                desc.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
                desc.Inputs.NumDescs = static_cast<UINT>(build.geometry.size());
                desc.Inputs.pGeometryDescs = build.geometry.data();
                desc.DestAccelerationStructureData = blases_.at(build.meshId).blas.GetGpuAddress();
                desc.ScratchAccelerationStructureData = scratch_.GetGpuAddress() + build.scratchOffset;

                D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC postbuild{};
                postbuild.InfoType = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE;
                postbuild.DestBuffer = postbuildInfo_.GetGpuAddress() + build.postbuildSlot * PostbuildStride;

                list->BuildRaytracingAccelerationStructure(&desc, 1, &postbuild);
                readbackSlots_[frameIndex_].emplace_back(build.meshId, build.postbuildSlot);
            }

            commands.UavBarrier(nullptr);
            commands.Transition(postbuildInfo_, D3D12_RESOURCE_STATE_COPY_SOURCE);
            commands.FlushBarriers();
            list->CopyBufferRegion(readback_[frameIndex_].GetResource(), 0, postbuildInfo_.GetResource(), 0,
                                   builds_.size() * PostbuildStride);
        }

        if (!compactions_.empty())
        {
            commands.FlushBarriers();

            for (const PendingCompaction& compaction : compactions_)
            {
                // After the swap in Prepare, `destination` holds the uncompacted source.
                list->CopyRaytracingAccelerationStructure(blases_.at(compaction.meshId).blas.GetGpuAddress(),
                                                          compaction.destination.GetGpuAddress(),
                                                          D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT);
            }

            commands.UavBarrier(nullptr);
        }

        commands.FlushBarriers();

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc{};
        desc.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        desc.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        desc.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        desc.Inputs.NumDescs = instanceCount_;
        desc.Inputs.InstanceDescs = instanceDescs_.GetGpuAddress(frameIndex_);
        desc.DestAccelerationStructureData = tlas_.GetGpuAddress();
        desc.ScratchAccelerationStructureData = scratch_.GetGpuAddress() + tlasScratchOffset_;
        list->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);

        // Sources of finished compactions are released (after this frame's fence) with the pending list.
        compactions_.clear();
    }

    RGBuffer RayTracingScene::AddToGraph(RenderGraph& graph)
    {
        const RGBuffer tlas = graph.ImportBuffer(tlas_);

        graph.AddPass(L"Build Ray Tracing Scene",
            [&](RGBuilder& builder) { builder.BuildAccelerationStructure(tlas); },
            [this](RGContext& context) { RecordBuilds(context.commands); });

        return tlas;
    }

    RayTracingSceneIndices RayTracingScene::GetIndices(const RGContext& context, RGBuffer tlas, const GpuScene& gpuScene) const
    {
        return { context.GetBuffer(tlas).GetSrvIndex(), gpuScene.GetDrawBufferIndex(), gpuScene.GetGeometryBufferIndex(),
                 gpuScene.GetMaterialBufferIndex() };
    }
}
