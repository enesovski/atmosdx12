configure_file(AtmosDX12.rc.in "${CMAKE_CURRENT_BINARY_DIR}/AtmosDX12.rc" @ONLY)

add_executable(AtmosDX12
    main.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/AtmosDX12.rc"
)

target_link_libraries(AtmosDX12 PRIVATE AtmosEditor)

if(MSVC)
    target_compile_options(AtmosDX12 PRIVATE /W4 /permissive- /utf-8)

    # Release builds are a normal windowed program (no console window); Debug keeps the console for logs.
    # main() stays the entry point either way.
    target_link_options(AtmosDX12 PRIVATE
        $<$<NOT:$<CONFIG:Debug>>:/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup>)
endif()

atmos_add_runtime_files(AtmosDX12)
