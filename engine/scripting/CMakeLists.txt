add_library(PlutoGEScripting
    src/HostFxrScriptRuntime.cpp
    src/TerrainScriptApi.cpp
    src/FoliageScriptApi.cpp
    src/UpscalerScriptApi.cpp
    src/LoadingScreenScriptApi.cpp
    src/FractureScriptApi.cpp
    src/TerrainVolumeScriptApi.cpp
    src/ComponentScriptApi.cpp
    src/ScriptEngine.cpp
    src/ScriptErrors.cpp
    src/ScriptFieldText.cpp
    src/ScriptLogging.cpp
    src/ScriptBuildProcess.cpp
)

add_library(PlutoGE::Scripting ALIAS PlutoGEScripting)

target_include_directories(PlutoGEScripting PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(PlutoGEScripting PUBLIC
    PlutoGE::glm
    PlutoGE::Core
    PlutoGE::Scene
    PlutoGE::Render
    ${CMAKE_DL_LIBS}
)
