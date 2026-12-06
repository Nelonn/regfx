project(regfx_example)

add_executable(regfx_sdl3_example
        graphics_context.cpp
        graphics_context.hpp
        main.cpp
        shaders.cpp
        effects_demo.cpp
        effects_demo.hpp
        typography_demo.cpp
        typography_demo.hpp
        swap_chain.hpp
        zoom.hpp
)

# Where main.cpp finds test_drawable.svg.
target_compile_definitions(regfx_sdl3_example PRIVATE
        REGFX_EXAMPLE_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

if (REGFX_GPU_OPENGL)
    target_sources(regfx_sdl3_example PRIVATE
            graphics_context_gl.cpp
            graphics_context_gl.hpp)
endif ()
if (REGFX_GPU_D3D12)
    target_sources(regfx_sdl3_example PRIVATE
            graphics_context_dx12.cpp
            graphics_context_dx12.hpp)
endif ()
if (REGFX_GPU_METAL)
    target_sources(regfx_sdl3_example PRIVATE
            graphics_context_metal.mm
            graphics_context_metal.hpp
            metal_impl.cpp)
endif ()
if (REGFX_GPU_VULKAN)
    target_sources(regfx_sdl3_example PRIVATE
            graphics_context_vk.cpp
            graphics_context_vk.hpp)
endif ()

target_link_libraries(regfx_sdl3_example PRIVATE regfx SDL3::SDL3)

if (REGFX_VIDEO)
    target_sources(regfx_sdl3_example PRIVATE video_demo.cpp video_demo.hpp)
endif ()

if (REGFX_IMGUI)
    target_link_libraries(regfx_sdl3_example PRIVATE imgui regfx_imgui)
    target_compile_definitions(regfx_sdl3_example PRIVATE REGFX_EXAMPLE_IMGUI)
endif ()

if (REGFX_GPU_VULKAN)
    if (APPLE) # Using MoltenVK from LunarG Vulkan SDK
        find_package(Vulkan REQUIRED)
        target_include_directories(regfx_sdl3_example PRIVATE ${Vulkan_INCLUDE_DIRS})
        target_link_libraries(regfx_sdl3_example PRIVATE ${Vulkan_LIBRARIES})
        target_link_libraries(regfx_sdl3_example PRIVATE "-framework QuartzCore")
    else ()
        target_link_libraries(regfx_sdl3_example PRIVATE Vulkan::Headers)
    endif ()
    target_compile_definitions(regfx_sdl3_example PRIVATE REGFX_GPU_VULKAN)
endif ()

if (APPLE)
    target_link_libraries(regfx_sdl3_example PRIVATE "-framework Metal" "-framework Foundation" "-framework QuartzCore")
endif ()

if (REGFX_GPU_D3D12 AND WIN32)
    target_link_libraries(regfx_sdl3_example PRIVATE d3d12 dxgi)
endif ()
