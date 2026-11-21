#pragma once

#include <cstdint>
#include <filesystem>

namespace atmos
{
    // Writes 8-bit RGBA pixels (already display-encoded) as a PNG; creates the folder. Throws on failure.
    void SavePng(const std::filesystem::path& path, uint32_t width, uint32_t height, uint32_t rowPitch,
                 const uint8_t* pixels);
}
