#include "assets/GltfLoader.h"
#include "core/Log.h"
#include "core/StringUtils.h"

#include <cgltf.h>
#include <mikktspace.h>

#include <cmath>
#include <format>
#include <memory>
#include <stdexcept>
#include <utility>

using namespace DirectX;

namespace atmos
{
    namespace
    {
        using GltfDataPtr = std::unique_ptr<cgltf_data, decltype(&cgltf_free)>;

        const cgltf_accessor* FindAttribute(const cgltf_primitive& primitive, cgltf_attribute_type type)
        {
            for (cgltf_size i = 0; i < primitive.attributes_count; ++i)
            {
                const cgltf_attribute& attribute = primitive.attributes[i];

                if (attribute.type == type && attribute.index == 0)
                    return attribute.data;
            }

            return nullptr;
        }

        std::filesystem::path ResolveTexturePath(const cgltf_texture_view& view, const std::filesystem::path& baseDirectory)
        {
            if (!view.texture || !view.texture->image)
                return {};

            const cgltf_image* image = view.texture->image;

            if (!image->uri || std::string_view(image->uri).starts_with("data:"))
            {
                log::Warning("glTF: embedded image '{}' is not supported yet", image->name ? image->name : "");
                return {};
            }

            std::string uri = image->uri;
            cgltf_decode_uri(uri.data());
            uri.resize(std::char_traits<char>::length(uri.c_str()));

            return (baseDirectory / std::filesystem::path(ToWide(uri))).lexically_normal();
        }

        MaterialData ConvertMaterial(const cgltf_material& material, const std::filesystem::path& baseDirectory)
        {
            MaterialData result;
            result.name = material.name ? material.name : "";
            result.alphaCutoff = material.alpha_cutoff;
            result.doubleSided = material.double_sided;
            result.emissiveFactor = { material.emissive_factor[0], material.emissive_factor[1],
                                      material.emissive_factor[2] };

            switch (material.alpha_mode)
            {
                case cgltf_alpha_mode_mask:  result.alphaMode = AlphaMode::Mask; break;
                case cgltf_alpha_mode_blend: result.alphaMode = AlphaMode::Blend; break;
                default:                     result.alphaMode = AlphaMode::Opaque; break;
            }

            auto setTexture = [&](MaterialTextureSlot slot, const cgltf_texture_view& view) {
                result.textures[static_cast<size_t>(slot)] = ResolveTexturePath(view, baseDirectory);
            };

            if (material.has_pbr_metallic_roughness)
            {
                const cgltf_pbr_metallic_roughness& pbr = material.pbr_metallic_roughness;
                result.baseColorFactor = { pbr.base_color_factor[0], pbr.base_color_factor[1],
                                           pbr.base_color_factor[2], pbr.base_color_factor[3] };
                result.metallicFactor = pbr.metallic_factor;
                result.roughnessFactor = pbr.roughness_factor;
                setTexture(MaterialTextureSlot::BaseColor, pbr.base_color_texture);
                setTexture(MaterialTextureSlot::MetallicRoughness, pbr.metallic_roughness_texture);
            }

            setTexture(MaterialTextureSlot::Normal, material.normal_texture);
            setTexture(MaterialTextureSlot::Occlusion, material.occlusion_texture);
            setTexture(MaterialTextureSlot::Emissive, material.emissive_texture);
            return result;
        }

        // MikkTSpace tangents (what Blender, Substance and Unreal bake normal maps against), for
        // primitives that ship without them. Shared vertices keep the last face's result, which agrees
        // whenever the file already splits vertices at UV and normal seams.
        struct TangentContext
        {
            MeshData* mesh;
            size_t firstIndex;
            int faceCount;
        };

        uint32_t GetCornerVertex(const SMikkTSpaceContext* context, int face, int corner)
        {
            const auto* data = static_cast<const TangentContext*>(context->m_pUserData);
            return data->mesh->indices[data->firstIndex + static_cast<size_t>(face) * 3 + corner];
        }

        void GenerateTangents(MeshData& mesh, size_t firstIndex)
        {
            SMikkTSpaceInterface callbacks{};
            callbacks.m_getNumFaces = [](const SMikkTSpaceContext* context) {
                return static_cast<const TangentContext*>(context->m_pUserData)->faceCount;
            };
            callbacks.m_getNumVerticesOfFace = [](const SMikkTSpaceContext*, int) { return 3; };
            callbacks.m_getPosition = [](const SMikkTSpaceContext* context, float out[], int face, int corner) {
                const auto* data = static_cast<const TangentContext*>(context->m_pUserData);
                const XMFLOAT3& p = data->mesh->positions[GetCornerVertex(context, face, corner)];
                out[0] = p.x; out[1] = p.y; out[2] = p.z;
            };
            callbacks.m_getNormal = [](const SMikkTSpaceContext* context, float out[], int face, int corner) {
                const auto* data = static_cast<const TangentContext*>(context->m_pUserData);
                const XMFLOAT3& n = data->mesh->attributes[GetCornerVertex(context, face, corner)].normal;
                out[0] = n.x; out[1] = n.y; out[2] = n.z;
            };
            callbacks.m_getTexCoord = [](const SMikkTSpaceContext* context, float out[], int face, int corner) {
                const auto* data = static_cast<const TangentContext*>(context->m_pUserData);
                const XMFLOAT2& uv = data->mesh->attributes[GetCornerVertex(context, face, corner)].uv;
                out[0] = uv.x; out[1] = uv.y;
            };
            callbacks.m_setTSpaceBasic = [](const SMikkTSpaceContext* context, const float tangent[], float sign, int face,
                                            int corner) {
                auto* data = static_cast<TangentContext*>(context->m_pUserData);
                data->mesh->attributes[GetCornerVertex(context, face, corner)].tangent =
                    { tangent[0], tangent[1], tangent[2], sign };
            };

            TangentContext data{ &mesh, firstIndex, static_cast<int>((mesh.indices.size() - firstIndex) / 3) };
            SMikkTSpaceContext context{ &callbacks, &data };

            if (!genTangSpaceDefault(&context))
                log::Warning("MikkTSpace failed; a primitive keeps default tangents");
        }

        // Appends one triangle primitive as a submesh, converted to engine space.
        void AppendPrimitive(MeshData& mesh, const cgltf_primitive& primitive, uint32_t materialIndex)
        {
            const cgltf_accessor* positions = FindAttribute(primitive, cgltf_attribute_type_position);

            if (primitive.type != cgltf_primitive_type_triangles || !positions)
            {
                log::Warning("glTF: skipping a non-triangle primitive in mesh '{}'", mesh.name);
                return;
            }

            const cgltf_accessor* normals = FindAttribute(primitive, cgltf_attribute_type_normal);
            const cgltf_accessor* tangents = FindAttribute(primitive, cgltf_attribute_type_tangent);
            const cgltf_accessor* uvs = FindAttribute(primitive, cgltf_attribute_type_texcoord);

            if (!normals)
                log::Warning("glTF: mesh '{}' has no normals; lighting will be flat", mesh.name);

            const size_t baseVertex = mesh.positions.size();

            for (cgltf_size i = 0; i < positions->count; ++i)
            {
                float position[3]{};
                float normal[3]{ 0.0f, 1.0f, 0.0f };
                float tangent[4]{ 1.0f, 0.0f, 0.0f, 1.0f };
                float uv[2]{};

                cgltf_accessor_read_float(positions, i, position, 3);

                if (normals)
                    cgltf_accessor_read_float(normals, i, normal, 3);

                if (tangents)
                    cgltf_accessor_read_float(tangents, i, tangent, 4);

                if (uvs)
                    cgltf_accessor_read_float(uvs, i, uv, 2);

                // Mirroring Z is an improper transform, so the bitangent sign flips too.
                mesh.positions.push_back({ position[0], position[1], -position[2] });
                mesh.attributes.push_back({ { normal[0], normal[1], -normal[2] },
                                            { tangent[0], tangent[1], -tangent[2], -tangent[3] },
                                            { uv[0], uv[1] } });
            }

            Submesh submesh;
            submesh.indexOffset = static_cast<uint32_t>(mesh.indices.size());
            submesh.materialIndex = materialIndex;

            if (primitive.indices)
            {
                for (cgltf_size i = 0; i < primitive.indices->count; ++i)
                {
                    const auto index = static_cast<uint32_t>(cgltf_accessor_read_index(primitive.indices, i));
                    mesh.indices.push_back(static_cast<uint32_t>(baseVertex) + index);
                }
            }
            else
            {
                for (cgltf_size i = 0; i < positions->count; ++i)
                    mesh.indices.push_back(static_cast<uint32_t>(baseVertex + i));
            }

            submesh.indexCount = static_cast<uint32_t>(mesh.indices.size()) - submesh.indexOffset;

            // Mirroring keeps the projected image identical, so glTF's counter-clockwise front
            // faces stay counter-clockwise on screen; the engine expects clockwise.
            for (size_t i = submesh.indexOffset; i + 2 < mesh.indices.size(); i += 3)
                std::swap(mesh.indices[i + 1], mesh.indices[i + 2]);

            if (!tangents)
                GenerateTangents(mesh, submesh.indexOffset);

            mesh.submeshes.push_back(submesh);
        }

        // glTF stores column-major matrices for column vectors; that memory layout is exactly a
        // row-major matrix for row vectors. Mirroring Z on both sides (S * M * S) negates every
        // element in row 2 or column 2, except the shared [2][2].
        XMFLOAT4X4 ToEngineSpace(const cgltf_float (&gltfMatrix)[16])
        {
            XMFLOAT4X4 matrix(gltfMatrix);

            for (int i = 0; i < 4; ++i)
            {
                if (i == 2)
                    continue;

                matrix.m[2][i] = -matrix.m[2][i];
                matrix.m[i][2] = -matrix.m[i][2];
            }

            return matrix;
        }
    }

    ModelData ImportGltfModel(const std::filesystem::path& path)
    {
        const std::string pathUtf8 = ToUtf8(path.wstring());
        const cgltf_options options{};

        cgltf_data* rawData = nullptr;

        if (cgltf_parse_file(&options, pathUtf8.c_str(), &rawData) != cgltf_result_success)
            throw std::runtime_error("Failed to parse glTF file: " + pathUtf8);

        const GltfDataPtr data(rawData, &cgltf_free);

        if (cgltf_load_buffers(&options, data.get(), pathUtf8.c_str()) != cgltf_result_success)
            throw std::runtime_error("Failed to load glTF buffers: " + pathUtf8);

        if (cgltf_validate(data.get()) != cgltf_result_success)
            throw std::runtime_error("Invalid glTF file: " + pathUtf8);

        const std::filesystem::path baseDirectory = path.parent_path();
        ModelData model;

        // Index materials.size() is the default material for primitives without one.
        for (cgltf_size m = 0; m < data->materials_count; ++m)
            model.materials.push_back(ConvertMaterial(data->materials[m], baseDirectory));

        const auto defaultMaterial = static_cast<uint32_t>(model.materials.size());
        bool usesDefaultMaterial = false;

        for (cgltf_size m = 0; m < data->meshes_count; ++m)
        {
            const cgltf_mesh& gltfMesh = data->meshes[m];

            MeshData& mesh = model.meshes.emplace_back();
            mesh.name = gltfMesh.name ? gltfMesh.name : std::format("Mesh {}", m);

            for (cgltf_size p = 0; p < gltfMesh.primitives_count; ++p)
            {
                const cgltf_material* material = gltfMesh.primitives[p].material;
                usesDefaultMaterial |= material == nullptr;

                const uint32_t materialIndex =
                    material ? static_cast<uint32_t>(material - data->materials) : defaultMaterial;
                AppendPrimitive(mesh, gltfMesh.primitives[p], materialIndex);
            }
        }

        if (usesDefaultMaterial)
            model.materials.push_back({ .name = "Default" });

        for (cgltf_size n = 0; n < data->nodes_count; ++n)
        {
            const cgltf_node& node = data->nodes[n];

            if (!node.mesh)
                continue;

            cgltf_float world[16];
            cgltf_node_transform_world(&node, world);
            model.instances.push_back({ static_cast<uint32_t>(node.mesh - data->meshes), ToEngineSpace(world) });
        }

        log::Info("Imported glTF '{}': {} meshes, {} materials, {} instances", path.filename().string(),
                  model.meshes.size(), model.materials.size(), model.instances.size());
        return model;
    }
}
