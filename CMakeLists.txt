cmake_minimum_required(VERSION 3.20.0)
project(PlutoGE VERSION 0.1.0 LANGUAGES C CXX)

include(CTest)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# PlutoGE does not use C++20 modules. Skip the per-source dependency scan that
# CMake otherwise runs before every C++20 compile (third_party restores it).
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

if (MSVC)
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/EHsc>")
    # Release keeps full optimisation but also writes .pdb symbols, so crash and hang dumps of the editor and runtime
    # can be read. /Zi does not change code generation; /DEBUG would switch the linker to /OPT:NOREF,NOICF, so the
    # Release defaults are restated after it.
    add_compile_options("$<$<CONFIG:Release>:/Zi>")
    add_link_options("$<$<CONFIG:Release>:/DEBUG>" "$<$<CONFIG:Release>:/OPT:REF>" "$<$<CONFIG:Release>:/OPT:ICF>")
endif()
set(PLUTO_MSVC_MAX_COMPILES "" CACHE STRING
    "Maximum concurrent compiles across a Visual Studio build (empty: one per core)")
if (CMAKE_GENERATOR MATCHES "Visual Studio")
    # Schedule individual compiles across every project, capped at the core
    # count, instead of a fixed /MP per project. Large targets like
    # PlutoGERender otherwise compile on a few cores while dependents wait.
    set(CMAKE_VS_GLOBALS "UseMultiToolTask=true" "EnforceProcessCountAcrossBuilds=true")
    if (PLUTO_MSVC_MAX_COMPILES)
        list(APPEND CMAKE_VS_GLOBALS "CL_MPCount=${PLUTO_MSVC_MAX_COMPILES}")
    endif()
endif()

option(PLUTO_BUILD_EDITOR "Build the PlutoGE Editor" ON)
option(PLUTO_BUILD_RUNTIME "Build the PlutoGE Runtime" ON)
option(PLUTO_EDITOR_WINDOWED "Build the Windows editor without a console window" OFF)
option(PLUTO_ENABLE_PCH "Precompile stable headers for larger PlutoGE targets" ON)

add_subdirectory(engine)

# PlutoGE ships a curated runtime layout. Dependency projects must not append
# their developer headers, libraries, samples, or data to the end-user package.
add_subdirectory(third_party EXCLUDE_FROM_ALL)

function(pluto_attach_streamline_runtime runtime_target)
    if (PLUTO_ENABLE_STREAMLINE AND PLUTO_STREAMLINE_RUNTIME_DLLS)
        add_custom_command(TARGET ${runtime_target} POST_BUILD
            # NvLowLatencyVk is a Reflex dependency, not a DLSS Super
            # Resolution dependency. Remove stale copies left by broader SDK
            # staging rules because Streamline validates every module it finds.
            COMMAND ${CMAKE_COMMAND} -E rm -f
                    "$<TARGET_FILE_DIR:${runtime_target}>/NvLowLatencyVk.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${PLUTO_STREAMLINE_RUNTIME_DLLS} "$<TARGET_FILE_DIR:${runtime_target}>"
            COMMAND_EXPAND_LISTS VERBATIM)
    else()
        # A build directory can be reconfigured from a Streamline-enabled
        # preset. Do not leave its modules in an FSR-only runtime layout.
        add_custom_command(TARGET ${runtime_target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E rm -f
                    "$<TARGET_FILE_DIR:${runtime_target}>/sl.interposer.dll"
                    "$<TARGET_FILE_DIR:${runtime_target}>/sl.common.dll"
                    "$<TARGET_FILE_DIR:${runtime_target}>/sl.dlss.dll"
                    "$<TARGET_FILE_DIR:${runtime_target}>/nvngx_dlss.dll"
                    "$<TARGET_FILE_DIR:${runtime_target}>/NvLowLatencyVk.dll"
            VERBATIM)
    endif()
endfunction()

# FSR 3.1 loads AMD's signed loader from the executable's directory, and the
# loader finds the upscaler module there (VulkanDevice's Fsr3Vulkan).
function(pluto_attach_fsr3_runtime runtime_target)
    if (PLUTO_FSR3_RUNTIME_DLLS)
        add_custom_command(TARGET ${runtime_target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${PLUTO_FSR3_RUNTIME_DLLS} "$<TARGET_FILE_DIR:${runtime_target}>"
            COMMAND_EXPAND_LISTS VERBATIM)
    endif()
endfunction()

# Shader-graph specialisation loads Slang dynamically (ShaderGraphVariantCache);
# without these modules graphs stay interpreted.
function(pluto_attach_slang_runtime runtime_target)
    if (PLUTO_SLANG_RUNTIME_DLLS)
        add_custom_command(TARGET ${runtime_target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${PLUTO_SLANG_RUNTIME_DLLS} "$<TARGET_FILE_DIR:${runtime_target}>"
            COMMAND_EXPAND_LISTS VERBATIM)
    endif()
endfunction()

if (PLUTO_BUILD_EDITOR)
    add_subdirectory(editor)
endif()

if (PLUTO_BUILD_RUNTIME)
    add_subdirectory(runtime)
endif()

# Editor-only target builds must also refresh the executable used by game exports.
# Keep runtime-only and explicitly editor-only configurations supported.
if (TARGET PlutoGEEditor AND TARGET PlutoGERuntime)
    add_dependencies(PlutoGEEditor PlutoGERuntime)
endif()
if (TARGET PlutoGEEditor AND TARGET PlutoGEServer)
    add_dependencies(PlutoGEEditor PlutoGEServer)
endif()

if (BUILD_TESTING)
    add_subdirectory(tests)
endif()

if (PLUTO_ENABLE_PCH)
    # Stable standard-library and third-party headers that most engine sources
    # parse through Engine.h, Scene.h and the render headers. Single-source
    # targets are left out: building their PCH would cost as much as it saves.
    set(PLUTO_PCH_HEADERS
        <algorithm> <array> <atomic> <chrono> <cmath> <cstddef> <cstdint>
        <cstring> <filesystem> <fstream> <functional> <future> <iostream>
        <limits> <map> <memory> <mutex> <optional> <set> <span> <sstream>
        <stdexcept> <string> <string_view> <unordered_map> <unordered_set>
        <utility> <variant> <vector>
        <glm/glm.hpp> <glm/gtc/matrix_transform.hpp> <glm/gtc/quaternion.hpp>
        <glm/gtc/type_ptr.hpp>)
    foreach(target PlutoGERender PlutoGEScene PlutoGEAssets PlutoGEEditorUI PlutoGERuntime)
        if (TARGET ${target})
            target_precompile_headers(${target} PRIVATE ${PLUTO_PCH_HEADERS})
        endif()
    endforeach()
    if (TARGET PlutoGEEditorUI)
        target_precompile_headers(PlutoGEEditorUI PRIVATE <imgui.h>)
    endif()
endif()

if (WIN32)
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION ".")
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_COMPONENT Runtime)
    include(InstallRequiredSystemLibraries)
endif()

if (TARGET OpenAL)
    install(FILES "$<TARGET_FILE:OpenAL>"
        DESTINATION .
        COMPONENT Runtime
    )
endif()

find_program(PLUTO_DOTNET_EXECUTABLE dotnet)
set(PLUTO_SCRIPT_CORE_PROJECT
    "${CMAKE_SOURCE_DIR}/engine/scripting/managed/PlutoGE.ScriptCore/PlutoGE.ScriptCore.csproj")
set(PLUTO_SCRIPT_CORE_OUTPUT
    "${CMAKE_SOURCE_DIR}/engine/scripting/managed/PlutoGE.ScriptCore/bin/Release/net8.0")

if (PLUTO_DOTNET_EXECUTABLE)
    file(GLOB_RECURSE PLUTO_SCRIPT_CORE_INPUTS CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/engine/scripting/managed/PlutoGE.ScriptCore/*.cs")
    list(FILTER PLUTO_SCRIPT_CORE_INPUTS EXCLUDE REGEX "/(bin|obj)/")
    # Depend on the generated input list too, so removing a source rebuilds SDK.
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/ScriptCoreInputs.txt"
        CONTENT "${PLUTO_SCRIPT_CORE_INPUTS}\n")
    set(PLUTO_SCRIPT_CORE_STAMP "${CMAKE_CURRENT_BINARY_DIR}/ScriptCore.stamp")
    set(PLUTO_SCRIPT_CORE_ARTIFACTS
        "${PLUTO_SCRIPT_CORE_OUTPUT}/PlutoGE.ScriptCore.dll"
        "${PLUTO_SCRIPT_CORE_OUTPUT}/PlutoGE.ScriptCore.deps.json"
        "${PLUTO_SCRIPT_CORE_OUTPUT}/PlutoGE.ScriptCore.runtimeconfig.json")
    add_custom_command(OUTPUT "${PLUTO_SCRIPT_CORE_STAMP}" ${PLUTO_SCRIPT_CORE_ARTIFACTS}
        COMMAND "${PLUTO_DOTNET_EXECUTABLE}" build "${PLUTO_SCRIPT_CORE_PROJECT}"
                --configuration Release --framework net8.0
        # dotnet may leave unchanged artifacts older than an edited source.
        COMMAND ${CMAKE_COMMAND} -E touch ${PLUTO_SCRIPT_CORE_ARTIFACTS}
                "${PLUTO_SCRIPT_CORE_STAMP}"
        DEPENDS ${PLUTO_SCRIPT_CORE_INPUTS} "${PLUTO_SCRIPT_CORE_PROJECT}"
                "${CMAKE_CURRENT_BINARY_DIR}/ScriptCoreInputs.txt"
        COMMENT "Building the PlutoGE managed scripting SDK"
        VERBATIM
    )
    add_custom_target(PlutoGEScriptCore ALL
        DEPENDS "${PLUTO_SCRIPT_CORE_STAMP}" ${PLUTO_SCRIPT_CORE_ARTIFACTS})
    if (TARGET PlutoGEEditor)
        add_dependencies(PlutoGEEditor PlutoGEScriptCore)
    endif()
else()
    message(WARNING "dotnet was not found; the installable ScriptCore SDK cannot be built")
endif()

# Check for missing targets to avoid packaging a broken runtime or SDK.
foreach(target
    PlutoGE::Import
    PlutoGE::Render
    PlutoGE::Assets
    PlutoGE::Core
    PlutoGE::Scene
    PlutoGE::Scripting
)
    if(TARGET ${target})
        message(STATUS "FOUND TARGET: ${target}")
    else()
        message(WARNING "MISSING TARGET: ${target}")
    endif()
endforeach()


install(DIRECTORY
    "${CMAKE_SOURCE_DIR}/engine/scripting/managed/PlutoGE.ScriptCore/"
    DESTINATION "SDK/PlutoGE.ScriptCore"
    COMPONENT SDK
    PATTERN "bin" EXCLUDE
    PATTERN "obj" EXCLUDE
    PATTERN "*.lscache" EXCLUDE
)
if (PLUTO_DOTNET_EXECUTABLE)
    install(DIRECTORY "${PLUTO_SCRIPT_CORE_OUTPUT}/"
        DESTINATION "SDK/PlutoGE.ScriptCore/bin/Release/net8.0"
        COMPONENT SDK
    )
endif()

install(FILES
    "${CMAKE_SOURCE_DIR}/README.md"
    "${CMAKE_SOURCE_DIR}/EXPORTING.md"
    "${CMAKE_SOURCE_DIR}/DISTRIBUTING.md"
    DESTINATION "Documentation"
    COMPONENT Documentation
)
install(FILES "${CMAKE_SOURCE_DIR}/LICENSE"
    DESTINATION .
    COMPONENT Documentation
)
install(FILES
    "${CMAKE_SOURCE_DIR}/editor/resources/fonts/MartianMono-OFL.txt"
    DESTINATION "Licenses"
    RENAME "MartianMono-OFL-1.1.txt"
    COMPONENT Documentation
)

function(pluto_install_dependency_license source_path output_name)
    if (EXISTS "${source_path}")
        install(FILES "${source_path}"
            DESTINATION "Licenses/ThirdParty"
            RENAME "${output_name}"
            COMPONENT Documentation
        )
    endif()
endfunction()

include(FetchContent)
FetchContent_GetProperties(glfw)
FetchContent_GetProperties(glm)
FetchContent_GetProperties(stb_image)
FetchContent_GetProperties(imgui)
FetchContent_GetProperties(imguizmo)
FetchContent_GetProperties(rmlui)
FetchContent_GetProperties(freetype)
FetchContent_GetProperties(tinygltf)
FetchContent_GetProperties(assimp)
FetchContent_GetProperties(meshoptimizer)
FetchContent_GetProperties(openal_soft)
FetchContent_GetProperties(bullet3)

pluto_install_dependency_license("${glfw_SOURCE_DIR}/LICENSE.md" "GLFW-LICENSE.md")
pluto_install_dependency_license("${glm_SOURCE_DIR}/copying.txt" "GLM-LICENSE.txt")
pluto_install_dependency_license("${stb_image_SOURCE_DIR}/LICENSE" "stb-LICENSE.txt")
pluto_install_dependency_license("${imgui_SOURCE_DIR}/LICENSE.txt" "Dear-ImGui-LICENSE.txt")
pluto_install_dependency_license("${imguizmo_SOURCE_DIR}/LICENSE" "ImGuizmo-LICENSE.txt")
pluto_install_dependency_license("${rmlui_SOURCE_DIR}/LICENSE.txt" "RmlUi-LICENSE.txt")
pluto_install_dependency_license("${freetype_SOURCE_DIR}/LICENSE.TXT" "FreeType-LICENSE.txt")
pluto_install_dependency_license("${tinygltf_SOURCE_DIR}/LICENSE" "tinygltf-LICENSE.txt")
pluto_install_dependency_license("${assimp_SOURCE_DIR}/LICENSE" "Assimp-LICENSE.txt")
pluto_install_dependency_license("${meshoptimizer_SOURCE_DIR}/LICENSE.md" "meshoptimizer-LICENSE.md")
pluto_install_dependency_license("${openal_soft_SOURCE_DIR}/COPYING" "OpenAL-Soft-COPYING.txt")
pluto_install_dependency_license("${bullet3_SOURCE_DIR}/LICENSE.txt" "Bullet-LICENSE.txt")

set(CPACK_PACKAGE_NAME "PlutoGE")
set(CPACK_PACKAGE_VENDOR "PlutoGE")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "PlutoGE 3D game engine and editor")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_SOURCE_DIR}/LICENSE")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_INSTALL_DIRECTORY "PlutoGE")
set(CPACK_PACKAGE_EXECUTABLES "PlutoGEEditor;PlutoGE Editor")
set(CPACK_CREATE_DESKTOP_LINKS "PlutoGEEditor")
if (WIN32)
set(CPACK_NSIS_DISPLAY_NAME "PlutoGE")
set(CPACK_NSIS_PACKAGE_NAME "PlutoGE")
set(CPACK_NSIS_EXECUTABLES_DIRECTORY ".")
set(CPACK_NSIS_MUI_ICON "${CMAKE_SOURCE_DIR}/packaging/branding/PlutoGE.ico")
set(CPACK_NSIS_MUI_UNIICON "${CMAKE_SOURCE_DIR}/packaging/branding/PlutoGE.ico")
set(CPACK_NSIS_ENABLE_UNINSTALL_BEFORE_INSTALL ON)
set(CPACK_NSIS_MODIFY_PATH OFF)
set(CPACK_NSIS_MUI_FINISHPAGE_RUN "PlutoGEEditor.exe")
endif()
set(CPACK_COMPONENTS_ALL Runtime SDK Documentation)
set(CPACK_INSTALL_CMAKE_PROJECTS
    "${CMAKE_BINARY_DIR};${PROJECT_NAME};Runtime;/"
    "${CMAKE_BINARY_DIR};${PROJECT_NAME};SDK;/"
    "${CMAKE_BINARY_DIR};${PROJECT_NAME};Documentation;/"
)
set(CPACK_MONOLITHIC_INSTALL ON)
if (WIN32)
    set(CPACK_GENERATOR "ZIP;NSIS64")
elseif (UNIX AND NOT APPLE)
    set(CPACK_GENERATOR "TGZ")
else()
    set(CPACK_GENERATOR "ZIP")
endif()
set(CPACK_SOURCE_GENERATOR "")
include(CPack)
