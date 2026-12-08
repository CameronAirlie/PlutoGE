add_library(PlutoGECore
    src/Engine.cpp
    src/SceneLoading.cpp
    src/LoadProfile.cpp
    src/LoadingScreenSession.cpp
    src/LoadingScreenRequest.cpp
    src/TaskPool.cpp
    src/FrameWorker.cpp
    src/ThreadPriority.cpp
    src/FramePacer.cpp
    src/PreciseWait.cpp
    src/CrashReporter.cpp
)

add_library(PlutoGE::Core ALIAS PlutoGECore)

target_include_directories(PlutoGECore PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(PlutoGECore PUBLIC
    # Add dependencies here
    PlutoGE::Audio
    PlutoGE::Platform
    PlutoGE::Render
    PlutoGE::Assets
    PlutoGE::Import
    PlutoGE::Scripting
)

if (WIN32)
    # PreciseWait raises the system timer resolution where high-resolution waitable timers are unavailable.
    # CrashReporter writes minidumps and walks stacks with DbgHelp.
    target_link_libraries(PlutoGECore PRIVATE winmm dbghelp)
endif()

# The build ID in crash reports and logs (CrashReporter.h GetBuildId). The file is checked at every build and
# rewritten only when the commit, dirty state or configuration changes.
set(PLUTO_BUILD_INFO_SOURCE "${CMAKE_CURRENT_BINARY_DIR}/generated/BuildInfo.cpp")
set(PLUTO_BUILD_INFO_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/cmake/WriteBuildInfo.cmake")
set(PLUTO_BUILD_INFO_ARGUMENTS
    "-DOUTPUT=${PLUTO_BUILD_INFO_SOURCE}" "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}" "-DVERSION=${PlutoGE_VERSION}")
execute_process(COMMAND "${CMAKE_COMMAND}" ${PLUTO_BUILD_INFO_ARGUMENTS} -DCONFIG=configure -P "${PLUTO_BUILD_INFO_SCRIPT}")
add_custom_target(PlutoGEBuildInfo
    COMMAND "${CMAKE_COMMAND}" ${PLUTO_BUILD_INFO_ARGUMENTS} "-DCONFIG=$<CONFIG>" -P "${PLUTO_BUILD_INFO_SCRIPT}"
    BYPRODUCTS "${PLUTO_BUILD_INFO_SOURCE}"
    COMMENT "Checking the build ID"
    VERBATIM)
target_sources(PlutoGECore PRIVATE "${PLUTO_BUILD_INFO_SOURCE}")
add_dependencies(PlutoGECore PlutoGEBuildInfo)
