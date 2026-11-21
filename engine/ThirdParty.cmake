# Third-party libraries, fetched at configure time and pinned to release tags.
include(FetchContent)

# cgltf: single-header glTF parser. SOURCE_SUBDIR points nowhere so only sources are downloaded.
FetchContent_Declare(cgltf
    GIT_REPOSITORY https://github.com/jkuhlmann/cgltf.git
    GIT_TAG v1.15
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR do-not-add-subdirectory
)

# nlohmann/json: header-only JSON, from the small release archive instead of the full repository.
FetchContent_Declare(nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)

# DirectXTex: texture loading (WIC/DDS), mip generation and BC compression.
# Our own thread pool parallelizes across textures, so OpenMP stays off.
set(BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(BUILD_SAMPLE OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(BUILD_DX11 ON CACHE BOOL "" FORCE)  # GPU BC7 compression (DirectCompute through D3D11)
set(BUILD_DX12 OFF CACHE BOOL "" FORCE)
set(ATMOS_DIRECTXTEX_SHADERS "${CMAKE_BINARY_DIR}/DirectXTexShaders")
file(MAKE_DIRECTORY "${ATMOS_DIRECTXTEX_SHADERS}")
set(COMPILED_SHADERS "${ATMOS_DIRECTXTEX_SHADERS}" CACHE PATH "" FORCE)
set(USE_PREBUILT_SHADERS ON CACHE BOOL "" FORCE)  # compiled below
set(BC_USE_OPENMP OFF CACHE BOOL "" FORCE)
FetchContent_Declare(DirectXTex
    GIT_REPOSITORY https://github.com/microsoft/DirectXTex.git
    GIT_TAG oct2025
    GIT_SHALLOW TRUE
)

# MikkTSpace: the tangent space authoring tools bake normal maps against (zlib license, plain C).
FetchContent_Declare(mikktspace
    GIT_REPOSITORY https://github.com/mmikk/MikkTSpace.git
    GIT_TAG 3e895b49d05ea07e4c2133156cfa94369e19e409
    SOURCE_SUBDIR do-not-add-subdirectory
)

FetchContent_MakeAvailable(cgltf nlohmann_json mikktspace)

add_library(mikktspace STATIC ${mikktspace_SOURCE_DIR}/mikktspace.c)
target_include_directories(mikktspace SYSTEM PUBLIC ${mikktspace_SOURCE_DIR})

# BC7 compression is orders of magnitude slower unoptimized, so DirectXTex is built with
# optimizations even in Debug (same debug CRT; only its own code is optimized).
block(SCOPE_FOR VARIABLES)
    set(CMAKE_CXX_FLAGS_DEBUG "/Zi /O2 /Ob2")
    FetchContent_MakeAvailable(DirectXTex)
endblock()

# DirectXTex's BC6H/BC7 DirectCompute encoders, compiled with FXC here (the same flags as its
# CompileShaders.cmd), so the build never depends on running that batch file.
find_program(ATMOS_FXC fxc.exe REQUIRED
    HINTS "${ATMOS_KITS_ROOT}bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64"
          "C:/Program Files (x86)/Windows Kits/10/bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64")

FetchContent_GetProperties(DirectXTex SOURCE_DIR ATMOS_DIRECTXTEX_SOURCE)  # set inside the block above
set(ATMOS_FXC_FLAGS /nologo /WX /Ges /Zpc /Qstrip_reflect)
set(ATMOS_DIRECTXTEX_SHADER_OUTPUTS)

foreach(shader IN ITEMS BC7Encode:TryMode456CS BC7Encode:TryMode137CS BC7Encode:TryMode02CS BC7Encode:EncodeBlockCS
                        BC6HEncode:TryModeG10CS BC6HEncode:TryModeLE10CS BC6HEncode:EncodeBlockCS)
    string(REPLACE ":" ";" parts ${shader})
    list(GET parts 0 file)
    list(GET parts 1 entry)
    set(source "${ATMOS_DIRECTXTEX_SOURCE}/DirectXTex/Shaders/${file}.hlsl")
    set(output "${ATMOS_DIRECTXTEX_SHADERS}/${file}_${entry}.inc")
    set(output40 "${ATMOS_DIRECTXTEX_SHADERS}/${file}_${entry}_cs40.inc")

    add_custom_command(
        OUTPUT ${output} ${output40}
        COMMAND ${ATMOS_FXC} ${source} ${ATMOS_FXC_FLAGS} /Tcs_5_0 /E${entry} /Fh${output} /Vn${file}_${entry}
        COMMAND ${ATMOS_FXC} ${source} ${ATMOS_FXC_FLAGS} /Tcs_4_0 /DEMULATE_F16C /E${entry} /Fh${output40} /Vn${file}_${entry}
        DEPENDS ${source}
        VERBATIM)
    list(APPEND ATMOS_DIRECTXTEX_SHADER_OUTPUTS ${output} ${output40})
endforeach()

add_custom_target(DirectXTexShaders DEPENDS ${ATMOS_DIRECTXTEX_SHADER_OUTPUTS})
add_dependencies(DirectXTex DirectXTexShaders)
