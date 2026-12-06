include(CMakePackageConfigHelpers)

# The shaders of the backends this regfx is built with, nothing of the others: prebuilt/<backend>/
# goes to share/regfx/shaders/<backend>/, where Resources finds "<backend>/NAME.rgsh".
function(_regfx_install_shaders prebuilt_dir)
    foreach(backend IN LISTS REGFX_SHADER_BACKENDS)
        if(NOT EXISTS "${prebuilt_dir}/${backend}")
            message(WARNING "regfx: no prebuilt ${backend} shaders in ${prebuilt_dir}")
            continue()
        endif()
        install(DIRECTORY "${prebuilt_dir}/${backend}/"
                DESTINATION "${CMAKE_INSTALL_DATADIR}/regfx/shaders/${backend}" FILES_MATCHING PATTERN "*.rgsh")
    endforeach()
endfunction()

set(_regfx_install_targets regfx regfx_unibreak)
set_target_properties(regfx_unibreak PROPERTIES EXPORT_NAME detail_unibreak)
if(REGFX_IMGUI)
    list(APPEND _regfx_install_targets regfx_imgui)
    install(FILES "${PROJECT_SOURCE_DIR}/imgui/imgui_impl_regfx.h"
            DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
    _regfx_install_shaders("${PROJECT_SOURCE_DIR}/imgui/prebuilt")
endif()
if(REGFX_COMPILER)
    list(APPEND _regfx_install_targets rgshaderlib rgshader)
    install(FILES "${PROJECT_SOURCE_DIR}/compiler/include/rgshader.hpp"
            DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
    if(WIN32)
        install(FILES "${DXC_DLL}" DESTINATION "${CMAKE_INSTALL_BINDIR}")
    endif()
endif()

install(TARGETS ${_regfx_install_targets} EXPORT regfxTargets
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(DIRECTORY "${PROJECT_SOURCE_DIR}/include/regfx"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}" FILES_MATCHING PATTERN "*.hpp")
if(REGFX_GPU_OPENGL)
    install(DIRECTORY "${PROJECT_SOURCE_DIR}/third_party/glad/glad"
                      "${PROJECT_SOURCE_DIR}/third_party/glad/KHR"
            DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}" FILES_MATCHING PATTERN "*.h")
endif()
if(REGFX_GPU_METAL)
    install(DIRECTORY "${PROJECT_SOURCE_DIR}/third_party/metal-cpp/"
            DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/regfx/metal-cpp"
            FILES_MATCHING PATTERN "*.hpp")
endif()
_regfx_install_shaders("${PROJECT_SOURCE_DIR}/prebuilt")

set(_regfx_cmake_dir "${CMAKE_INSTALL_LIBDIR}/cmake/regfx")
configure_package_config_file("${CMAKE_CURRENT_LIST_DIR}/regfxConfig.cmake.in"
        "${CMAKE_CURRENT_BINARY_DIR}/regfxConfig.cmake"
        INSTALL_DESTINATION "${_regfx_cmake_dir}"
        PATH_VARS CMAKE_INSTALL_DATADIR)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/regfxConfigVersion.cmake"
        VERSION "${PROJECT_VERSION}" COMPATIBILITY SameMinorVersion)
install(EXPORT regfxTargets NAMESPACE regfx:: DESTINATION "${_regfx_cmake_dir}")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/regfxConfig.cmake"
              "${CMAKE_CURRENT_BINARY_DIR}/regfxConfigVersion.cmake"
        DESTINATION "${_regfx_cmake_dir}")
