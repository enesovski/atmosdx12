#include "graphics/rendergraph/RenderGraph.h"
#include "graphics/rendergraph/TransientResourcePool.h"
#include "graphics/d3d12/CommandContext.h"
#include "graphics/d3d12/D3D12Utils.h"
#include "graphics/d3d12/GpuProfiler.h"
#include "core/Assert.h"
#include "core/Log.h"
#include "core/StringUtils.h"

#include <algorithm>
#include <string>

namespace atmos
{
    namespace
    {
        constexpr D3D12_RESOURCE_STATES ShaderReadState =
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    }

    // --- RGContext / RGBuilder ---------------------------------------------------------

    Texture& RGContext::GetTexture(RGTexture handle) const
    {
        Texture* texture = graph_.resources_[handle.index].texture;
        ATMOS_ASSERT(texture, "Texture was not declared by this pass");
        return *texture;
    }

    Buffer& RGContext::GetBuffer(RGBuffer handle) const
    {
        Buffer* buffer = graph_.resources_[handle.index].buffer;
        ATMOS_ASSERT(buffer, "Buffer was not declared by this pass");
        return *buffer;
    }

    RGTexture RGBuilder::ReadTexture(RGTexture texture)
    {
        graph_.AddAccess(passIndex_, texture.index, RenderGraph::Access::ShaderRead, LoadOp::Load, All);
        return texture;
    }

    RGTexture RGBuilder::WriteColor(RGTexture texture, LoadOp loadOp)
    {
        graph_.AddAccess(passIndex_, texture.index, RenderGraph::Access::ColorWrite, loadOp, All);
        return texture;
    }

    RGTexture RGBuilder::WriteDepth(RGTexture texture, LoadOp loadOp, uint32_t slice)
    {
        graph_.AddAccess(passIndex_, texture.index, RenderGraph::Access::DepthWrite, loadOp, slice);
        return texture;
    }

    RGTexture RGBuilder::ReadDepth(RGTexture texture)
    {
        graph_.AddAccess(passIndex_, texture.index, RenderGraph::Access::DepthRead, LoadOp::Load, All);
        return texture;
    }

    RGTexture RGBuilder::ReadWriteTexture(RGTexture texture, uint32_t mip)
    {
        graph_.AddAccess(passIndex_, texture.index, RenderGraph::Access::ReadWrite, LoadOp::Load, mip);
        return texture;
    }

    RGBuffer RGBuilder::ReadBuffer(RGBuffer buffer)
    {
        graph_.AddAccess(passIndex_, buffer.index, RenderGraph::Access::ShaderRead, LoadOp::Load, All);
        return buffer;
    }

    RGBuffer RGBuilder::ReadWriteBuffer(RGBuffer buffer)
    {
        graph_.AddAccess(passIndex_, buffer.index, RenderGraph::Access::ReadWrite, LoadOp::Load, All);
        return buffer;
    }

    RGBuffer RGBuilder::BuildAccelerationStructure(RGBuffer buffer)
    {
        graph_.AddAccess(passIndex_, buffer.index, RenderGraph::Access::AccelerationStructureBuild, LoadOp::Load, All);
        return buffer;
    }

    RGBuffer RGBuilder::ReadAccelerationStructure(RGBuffer buffer)
    {
        graph_.AddAccess(passIndex_, buffer.index, RenderGraph::Access::AccelerationStructureRead, LoadOp::Load, All);
        return buffer;
    }

    RGTexture RGBuilder::CopySource(RGTexture texture)
    {
        graph_.AddAccess(passIndex_, texture.index, RenderGraph::Access::CopySource, LoadOp::Load, All);
        return texture;
    }

    RGTexture RGBuilder::CopyDestination(RGTexture texture)
    {
        graph_.AddAccess(passIndex_, texture.index, RenderGraph::Access::CopyDestination, LoadOp::DontCare, All);
        return texture;
    }

    void RGBuilder::SetSideEffects()
    {
        graph_.passes_[passIndex_].hasSideEffects = true;
    }

    // --- RenderGraph -------------------------------------------------------------------

    RenderGraph::RenderGraph(TransientResourcePool& pool)
        : pool_(pool)
    {
    }

    RGTexture RenderGraph::CreateTexture(const TextureDesc& desc)
    {
        resources_.push_back({ .textureDesc = desc });
        return { static_cast<uint32_t>(resources_.size() - 1) };
    }

    RGBuffer RenderGraph::CreateBuffer(const BufferDesc& desc)
    {
        resources_.push_back({ .isBuffer = true, .bufferDesc = desc });
        return { static_cast<uint32_t>(resources_.size() - 1) };
    }

    RGTexture RenderGraph::ImportTexture(Texture& texture, D3D12_RESOURCE_STATES finalState)
    {
        resources_.push_back({ .textureDesc = texture.GetDesc(), .texture = &texture, .imported = true,
                               .finalState = finalState });
        return { static_cast<uint32_t>(resources_.size() - 1) };
    }

    RGBuffer RenderGraph::ImportBuffer(Buffer& buffer)
    {
        resources_.push_back({ .isBuffer = true, .bufferDesc = buffer.GetDesc(), .buffer = &buffer, .imported = true });
        return { static_cast<uint32_t>(resources_.size() - 1) };
    }

    void RenderGraph::AddAccess(size_t passIndex, uint32_t resource, Access access, LoadOp loadOp, uint32_t subresource)
    {
        ATMOS_ASSERT(resource < resources_.size(), "Resource handle is not from this graph");
        passes_[passIndex].accesses.push_back({ resource, access, loadOp, subresource });
    }

    bool RenderGraph::Writes(const PassAccess& access)
    {
        return access.access == Access::ColorWrite || access.access == Access::DepthWrite ||
               access.access == Access::ReadWrite || access.access == Access::CopyDestination ||
               access.access == Access::AccelerationStructureBuild;
    }

    bool RenderGraph::OverwritesWholeResource(const PassAccess& access)
    {
        return (access.access == Access::ColorWrite || access.access == Access::DepthWrite ||
                access.access == Access::CopyDestination) &&
               access.loadOp != LoadOp::Load && access.subresource == RGBuilder::All;
    }

    bool RenderGraph::ReadsPreviousContents(const PassAccess& access)
    {
        return !Writes(access) || access.access == Access::ReadWrite || !OverwritesWholeResource(access);
    }

    void RenderGraph::Execute(CommandContext& commands, GpuProfiler* profiler)
    {
        CullPasses();
        DeriveTransientUsage();

        for (Pass& pass : passes_)
        {
            if (!pass.culled)
                ExecutePass(pass, commands, profiler);
        }

        for (Resource& resource : resources_)
        {
            if (resource.imported && !resource.isBuffer)
                commands.Transition(*resource.texture, resource.finalState);
        }
    }

    // Backwards walk: a pass lives if it has side effects or writes a resource a later live pass
    // reads (or an import). A whole-resource overwrite ends the need for earlier writers.
    void RenderGraph::CullPasses()
    {
        std::vector<bool> needed(resources_.size(), false);

        for (size_t i = 0; i < resources_.size(); ++i)
            needed[i] = resources_[i].imported;

        for (auto pass = passes_.rbegin(); pass != passes_.rend(); ++pass)
        {
            const bool writesNeeded = std::ranges::any_of(pass->accesses, [&](const PassAccess& access) {
                return Writes(access) && needed[access.resource];
            });

            pass->culled = !pass->hasSideEffects && !writesNeeded;

            if (pass->culled)
                continue;

            for (const PassAccess& access : pass->accesses)
            {
                if (OverwritesWholeResource(access))
                    needed[access.resource] = false;
            }

            for (const PassAccess& access : pass->accesses)
            {
                if (ReadsPreviousContents(access))
                    needed[access.resource] = true;
            }
        }
    }

    void RenderGraph::DeriveTransientUsage()
    {
        for (Resource& resource : resources_)
        {
            if (resource.imported)
                continue;

            resource.textureDesc.usage = TextureUsage::None;
            resource.bufferDesc.usage = BufferUsage::None;
        }

        for (const Pass& pass : passes_)
        {
            if (pass.culled)
                continue;

            for (const PassAccess& access : pass.accesses)
            {
                Resource& resource = resources_[access.resource];

                if (resource.imported)
                    continue;

                if (resource.isBuffer)
                {
                    if (access.access == Access::AccelerationStructureBuild ||
                        access.access == Access::AccelerationStructureRead)
                        continue;

                    const BufferUsage usage = access.access == Access::ReadWrite ? BufferUsage::UnorderedAccess
                                                                                 : BufferUsage::ShaderResource;
                    resource.bufferDesc.usage = resource.bufferDesc.usage | usage;
                    continue;
                }

                TextureUsage& usage = resource.textureDesc.usage;

                switch (access.access)
                {
                    case Access::ShaderRead: usage = usage | TextureUsage::ShaderResource; break;
                    case Access::ColorWrite: usage = usage | TextureUsage::RenderTarget; break;
                    case Access::DepthWrite:
                    case Access::DepthRead:  usage = usage | TextureUsage::DepthStencil; break;
                    case Access::ReadWrite:  usage = usage | TextureUsage::UnorderedAccess; break;
                    case Access::CopySource:
                    case Access::CopyDestination:
                    case Access::AccelerationStructureBuild:
                    case Access::AccelerationStructureRead: break;
                }
            }
        }
    }

    RenderGraph::Resource& RenderGraph::Resolve(uint32_t index)
    {
        Resource& resource = resources_[index];

        if (resource.isBuffer && !resource.buffer)
            resource.buffer = &pool_.AcquireBuffer(resource.bufferDesc);
        else if (!resource.isBuffer && !resource.texture)
            resource.texture = &pool_.AcquireTexture(resource.textureDesc);

        return resource;
    }

    void RenderGraph::ExecutePass(Pass& pass, CommandContext& commands, GpuProfiler* profiler)
    {
        struct RequiredState
        {
            uint32_t resource;
            D3D12_RESOURCE_STATES state;
            bool uav;
        };

        std::vector<RequiredState> requiredStates;
        std::vector<Texture*> colorTargets;
        Texture* depthTarget = nullptr;
        uint32_t depthSlice = 0;
        bool readOnlyDepth = true;

        for (const PassAccess& access : pass.accesses)
        {
            Resource& resource = Resolve(access.resource);
            D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;

            // No transitions: order after the last build with a UAV barrier.
            if (access.access == Access::AccelerationStructureBuild || access.access == Access::AccelerationStructureRead)
            {
                if (resource.lastAccessWasUav)
                    commands.UavBarrier(resource.buffer->GetResource());

                resource.lastAccessWasUav = access.access == Access::AccelerationStructureBuild;
                resource.usedThisFrame = true;
                continue;
            }

            switch (access.access)
            {
                case Access::ShaderRead: state = ShaderReadState; break;
                case Access::ReadWrite:  state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS; break;
                case Access::ColorWrite:
                    state = D3D12_RESOURCE_STATE_RENDER_TARGET;
                    colorTargets.push_back(resource.texture);
                    break;
                case Access::DepthWrite:
                    state = D3D12_RESOURCE_STATE_DEPTH_WRITE;
                    depthTarget = resource.texture;
                    depthSlice = access.subresource == RGBuilder::All ? 0 : access.subresource;
                    readOnlyDepth = false;
                    break;
                case Access::DepthRead:
                    state = D3D12_RESOURCE_STATE_DEPTH_READ;
                    depthTarget = resource.texture;
                    break;
                case Access::CopySource:      state = D3D12_RESOURCE_STATE_COPY_SOURCE; break;
                case Access::CopyDestination: state = D3D12_RESOURCE_STATE_COPY_DEST; break;
            }

            auto existing = std::ranges::find(requiredStates, access.resource, &RequiredState::resource);

            if (existing != requiredStates.end())
            {
                existing->state |= state;
                existing->uav |= access.access == Access::ReadWrite;
            }
            else
            {
                requiredStates.push_back({ access.resource, state, access.access == Access::ReadWrite });
            }
        }

        for (const RequiredState& required : requiredStates)
        {
            Resource& resource = resources_[required.resource];

            if (resource.isBuffer)
            {
                // Buffers decay to COMMON between frames; the first use this frame starts from there.
                if (!resource.usedThisFrame)
                    commands.MarkDecayedToCommon(*resource.buffer);

                if (required.uav && resource.lastAccessWasUav)
                    commands.UavBarrier(resource.buffer->GetResource());

                commands.Transition(*resource.buffer, required.state);
            }
            else
            {
                if (required.uav && resource.lastAccessWasUav)
                    commands.UavBarrier(resource.texture->GetResource());

                commands.Transition(*resource.texture, required.state);
            }

            resource.lastAccessWasUav = required.uav;
            resource.usedThisFrame = true;
        }

        const ScopedGpuEvent event(commands, pass.name.c_str());
        const uint32_t scope = profiler ? profiler->BeginScope(commands.GetNativeCommandList(), pass.name) : 0;

        if (!colorTargets.empty() || depthTarget)
            commands.SetRenderTargets(colorTargets, depthTarget, readOnlyDepth, depthSlice);

        for (const PassAccess& access : pass.accesses)
        {
            if (access.loadOp != LoadOp::Clear)
                continue;

            Texture& texture = *resources_[access.resource].texture;

            if (access.access == Access::ColorWrite)
                commands.ClearRenderTarget(texture);
            else if (access.access == Access::DepthWrite)
                commands.ClearDepth(texture, access.subresource == RGBuilder::All ? 0 : access.subresource);
        }

        // Passes that record through the native command list (the ImGui overlay) never flush, so the
        // declared transitions must be in the list before the pass records anything.
        commands.FlushBarriers();

        RGContext context(commands, *this);
        pass.execute(context);

        if (profiler)
            profiler->EndScope(commands.GetNativeCommandList(), scope);
    }

    const std::wstring& RenderGraph::GetName(const Resource& resource) const
    {
        return resource.isBuffer ? resource.bufferDesc.debugName : resource.textureDesc.debugName;
    }

    std::vector<RenderPassInfo> RenderGraph::GetPassInfos() const
    {
        std::vector<RenderPassInfo> infos;
        infos.reserve(passes_.size());

        for (const Pass& pass : passes_)
            infos.push_back({ .name = pass.name, .culled = pass.culled, .accesses = DescribeAccesses(pass) });

        return infos;
    }

    std::vector<RenderResourceInfo> RenderGraph::GetResourceInfos() const
    {
        std::vector<RenderResourceInfo> infos;
        infos.reserve(resources_.size());

        for (const Resource& resource : resources_)
            infos.push_back({ GetName(resource), DescribeResource(resource), resource.imported });

        return infos;
    }

    std::vector<std::string> RenderGraph::DescribeAccesses(const Pass& pass) const
    {
        static constexpr const char* AccessNames[] = { "read", "color", "depth-write", "depth-read", "uav", "copy-src",
                                                       "copy-dst", "as-build", "as-read" };
        static constexpr const char* LoadOpNames[] = { "load", "clear", "dont-care" };

        std::vector<std::string> accesses;

        for (const PassAccess& access : pass.accesses)
        {
            std::string text = std::format("{}({}", ToUtf8(GetName(resources_[access.resource])),
                                           AccessNames[static_cast<int>(access.access)]);

            if (access.access == Access::ColorWrite || access.access == Access::DepthWrite)
                text += std::format(", {}", LoadOpNames[static_cast<int>(access.loadOp)]);

            if (access.subresource != RGBuilder::All)
                text += std::format(", sub {}", access.subresource);

            accesses.push_back(text + ")");
        }

        return accesses;
    }

    std::string RenderGraph::DescribeResource(const Resource& resource)
    {
        if (resource.isBuffer)
            return std::format("buffer {} B", resource.bufferDesc.size);

        const TextureDesc& desc = resource.textureDesc;
        return std::format("texture {}x{}x{} {}", desc.width, desc.height, desc.arraySize, GetFormatName(desc.format));
    }

    void RenderGraph::LogSummary() const
    {
        log::Info("Render graph: {} passes, {} resources", passes_.size(), resources_.size());

        for (const Pass& pass : passes_)
        {
            std::string accesses;

            for (const std::string& access : DescribeAccesses(pass))
                accesses += " " + access;

            log::Info("  [{}] {}:{}", pass.culled ? "culled" : "live", ToUtf8(pass.name), accesses);
        }

        for (const Resource& resource : resources_)
        {
            log::Info("  {} {} {}", ToUtf8(GetName(resource)), DescribeResource(resource),
                      resource.imported ? "imported" : "transient");
        }
    }
}
