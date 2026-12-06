# The WebGPU implementation regfx's WebGPU backend (src/backend_webgpu.cpp) is built against.
# The backend uses only the standard webgpu.h (webgpu-native/webgpu-headers), so any of these
# works:
#
#   Emscripten         the emdawnwebgpu port of Emscripten (--use-port=emdawnwebgpu); WebGPU of
#                      the browser.
#   REGFX_WEBGPU_TARGET  a target that already exists, e.g. webgpu_dawn of a Dawn added with
#                      add_subdirectory, or an imported target of your own.
#   REGFX_WGPU_NATIVE_DIR  an unpacked wgpu-native release (include/webgpu/webgpu.h, lib/).
#   Dawn               find_package(Dawn CONFIG): dawn::webgpu_dawn of an installed Dawn.

function(regfx_find_webgpu out_target)
    if (EMSCRIPTEN)
        if (NOT TARGET regfx_webgpu)
            add_library(regfx_webgpu INTERFACE)
            target_compile_options(regfx_webgpu INTERFACE "--use-port=emdawnwebgpu")
            target_link_options(regfx_webgpu INTERFACE "--use-port=emdawnwebgpu")
            if (REGFX_INSTALL)
                install(TARGETS regfx_webgpu EXPORT regfxTargets)
            endif ()
        endif ()
        set(${out_target} regfx_webgpu PARENT_SCOPE)
        return()
    endif ()

    if (REGFX_WEBGPU_TARGET)
        if (NOT TARGET ${REGFX_WEBGPU_TARGET})
            message(FATAL_ERROR "REGFX_WEBGPU_TARGET: there is no target ${REGFX_WEBGPU_TARGET}")
        endif ()
        set(${out_target} ${REGFX_WEBGPU_TARGET} PARENT_SCOPE)
        return()
    endif ()

    if (REGFX_WGPU_NATIVE_DIR)
        if (NOT EXISTS "${REGFX_WGPU_NATIVE_DIR}/include/webgpu/webgpu.h")
            message(FATAL_ERROR "REGFX_WGPU_NATIVE_DIR: no include/webgpu/webgpu.h in ${REGFX_WGPU_NATIVE_DIR}")
        endif ()
        if (NOT TARGET regfx::wgpu_native)
            # The shared library: the static one needs the system libraries Rust links by hand.
            find_library(REGFX_WGPU_NATIVE_LIBRARY NAMES wgpu_native wgpu_native.dll
                    PATHS "${REGFX_WGPU_NATIVE_DIR}/lib" NO_DEFAULT_PATH REQUIRED)
            add_library(regfx::wgpu_native UNKNOWN IMPORTED)
            set_target_properties(regfx::wgpu_native PROPERTIES
                    IMPORTED_LOCATION "${REGFX_WGPU_NATIVE_LIBRARY}"
                    INTERFACE_INCLUDE_DIRECTORIES "${REGFX_WGPU_NATIVE_DIR}/include")
            if (WIN32 AND EXISTS "${REGFX_WGPU_NATIVE_DIR}/lib/wgpu_native.dll.lib")
                set_target_properties(regfx::wgpu_native PROPERTIES
                        IMPORTED_IMPLIB "${REGFX_WGPU_NATIVE_DIR}/lib/wgpu_native.dll.lib")
            endif ()
        endif ()
        message(STATUS "regfx WebGPU: wgpu-native at ${REGFX_WGPU_NATIVE_DIR}")
        set(${out_target} regfx::wgpu_native PARENT_SCOPE)
        return()
    endif ()

    find_package(Dawn CONFIG QUIET)
    if (TARGET dawn::webgpu_dawn)
        message(STATUS "regfx WebGPU: Dawn (dawn::webgpu_dawn)")
        set(${out_target} dawn::webgpu_dawn PARENT_SCOPE)
        return()
    endif ()

    message(FATAL_ERROR "REGFX_GPU_WEBGPU needs a WebGPU implementation: set REGFX_WEBGPU_TARGET, "
            "REGFX_WGPU_NATIVE_DIR, or make an installed Dawn findable (Dawn_DIR / CMAKE_PREFIX_PATH)")
endfunction()
