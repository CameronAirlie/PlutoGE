add_executable(PlutoGERuntime
    src/main.cpp
    src/RuntimeProfiler.cpp
    ../editor/ui/src/EditorProfiler.cpp
    ../editor/ui/src/panels/ProfilerPanel.cpp
    ../editor/ui/src/panels/ProfilerTimeline.cpp
    ../editor/ui/src/panels/Panel.cpp
)

if (WIN32)
    target_sources(PlutoGERuntime PRIVATE resources/PlutoGERuntime.rc)

    set_target_properties(PlutoGERuntime PROPERTIES WIN32_EXECUTABLE TRUE)
endif()

target_include_directories(PlutoGERuntime
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${PROJECT_SOURCE_DIR}/editor/ui/include
)

if (CMAKE_LINK_GROUP_USING_RESCAN_SUPPORTED)
    target_link_libraries(PlutoGERuntime PRIVATE
        "$<LINK_GROUP:RESCAN,PlutoGE::Platform,PlutoGE::Render,PlutoGE::Assets,PlutoGE::Core,PlutoGE::Scene,PlutoGE::Import,PlutoGE::Scripting>"
    )
else()
    target_link_libraries(PlutoGERuntime PRIVATE
        PlutoGE::Platform PlutoGE::Render PlutoGE::Assets PlutoGE::Core
        PlutoGE::Scene PlutoGE::Import PlutoGE::Scripting
    )
endif()

# The runtime profiler draws its ImGui window through the game's Vulkan device.
target_link_libraries(PlutoGERuntime PRIVATE PlutoGE::glm PlutoGE::imgui PlutoGE::glfw)

add_dependencies(PlutoGERuntime PlutoGE::Platform PlutoGE::Render PlutoGE::Assets PlutoGE::Core PlutoGE::Scene)
pluto_attach_streamline_runtime(PlutoGERuntime)
pluto_attach_fsr3_runtime(PlutoGERuntime)
pluto_attach_slang_runtime(PlutoGERuntime)
if (TARGET PlutoGERhiShaders)
    add_dependencies(PlutoGERuntime PlutoGERhiShaders)
    if (CMAKE_VERSION VERSION_GREATER_EQUAL 3.26)
        set(PLUTO_SHADER_COPY_COMMAND copy_directory_if_different)
    else()
        set(PLUTO_SHADER_COPY_COMMAND copy_directory)
    endif()
    add_custom_command(TARGET PlutoGERuntime POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E ${PLUTO_SHADER_COPY_COMMAND}
            "$<TARGET_PROPERTY:PlutoGERhiShaders,PLUTO_SHADER_DIRECTORY>"
            "$<TARGET_FILE_DIR:PlutoGERuntime>/Shaders"
    )
endif()

if (TARGET OpenAL)
    add_custom_command(TARGET PlutoGERuntime POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:OpenAL>
            $<TARGET_FILE_DIR:PlutoGERuntime>/$<TARGET_FILE_NAME:OpenAL>
    )
endif()

install(TARGETS PlutoGERuntime
    RUNTIME DESTINATION .
    COMPONENT Runtime
)

# Console entry point: uses CPU engine services without creating a window/device.
add_executable(PlutoGEServer src/server_main.cpp)
get_target_property(_pluto_runtime_libraries PlutoGERuntime LINK_LIBRARIES)
target_link_libraries(PlutoGEServer PRIVATE ${_pluto_runtime_libraries})
install(TARGETS PlutoGEServer RUNTIME DESTINATION . COMPONENT Runtime)

if (TARGET OpenAL)
    add_custom_command(TARGET PlutoGEServer POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:OpenAL> $<TARGET_FILE_DIR:PlutoGEServer>/$<TARGET_FILE_NAME:OpenAL>)
endif()
pluto_attach_slang_runtime(PlutoGEServer)
