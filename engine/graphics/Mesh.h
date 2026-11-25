#pragma once

#include "graphics/MeshData.h"
#include "graphics/d3d12/Buffer.h"

#include <DirectXCollision.h>

#include <span>
#include <string>
#include <vector>

namespace atmos
{
    class GraphicsDevice;
    class UploadQueue;

    // Position and attribute streams (vertex pulling), 32-bit indices, submeshes, bounds.
    class Mesh
    {
    public:
        // Records uploads; drawable once the upload queue completed them.
        Mesh(GraphicsDevice& device, UploadQueue& uploadQueue, const MeshData& data);

        const Buffer& GetPositionBuffer() const { return positions_; }
        const Buffer& GetAttributeBuffer() const { return attributes_; }
        const Buffer& GetIndexBuffer() const { return indices_; }
        std::span<const Submesh> GetSubmeshes() const { return submeshes_; }
        const DirectX::BoundingBox& GetLocalBounds() const { return localBounds_; }
        const DirectX::BoundingBox& GetSubmeshBounds(size_t submesh) const { return submeshBounds_[submesh]; }
        const std::string& GetName() const { return name_; }

        // Unique for the process lifetime, so caches keyed by it never confuse a new mesh at an old address.
        uint64_t GetId() const { return id_; }

    private:
        Buffer positions_;
        Buffer attributes_;
        Buffer indices_;
        std::vector<Submesh> submeshes_;
        DirectX::BoundingBox localBounds_;
        std::vector<DirectX::BoundingBox> submeshBounds_;
        std::string name_;
        uint64_t id_;
    };
}
