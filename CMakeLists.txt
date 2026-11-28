cmake_minimum_required(VERSION 3.25)

project(AtmosDX12 VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Executables (with their shaders and DXC DLLs) land in build/bin/<config>/.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

add_subdirectory(engine)
add_subdirectory(editor)
add_subdirectory(app)

set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT AtmosDX12)
