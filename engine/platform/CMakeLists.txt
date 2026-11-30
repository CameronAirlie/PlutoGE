add_library(PlutoGEContent src/ContentPack.cpp src/ContentPackWriter.cpp src/ContentPackCodec.cpp src/ContentPackReport.cpp src/ContentText.cpp src/ContentPatching.cpp src/ContentCipher.cpp src/ContentDigest.cpp src/FilesystemPaths.cpp)
add_library(PlutoGE::Content ALIAS PlutoGEContent)
target_include_directories(PlutoGEContent PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_include_directories(PlutoGEContent PRIVATE
    $<TARGET_PROPERTY:zlibstatic,SOURCE_DIR> $<TARGET_PROPERTY:zlibstatic,BINARY_DIR>)
target_link_libraries(PlutoGEContent PRIVATE zlibstatic PlutoGE::zstd)
target_compile_features(PlutoGEContent PUBLIC cxx_std_20)

add_library(PlutoGEPlatform
    src/CustomWindowFrame.cpp
    src/RelativeMouseInput.cpp
    src/Window.cpp
)
if (WIN32)
    target_sources(PlutoGEPlatform PRIVATE src/win32/Win32RawMouseInput.cpp)
endif()

add_library(PlutoGE::Platform ALIAS PlutoGEPlatform)


target_link_libraries(PlutoGEPlatform PUBLIC
    PlutoGE::Content
    PlutoGE::glfw
)
# Window loads the OpenGL dispatch table for OpenGL client windows.
target_link_libraries(PlutoGEPlatform PRIVATE PlutoGE::glad)

if (WIN32)
    target_link_libraries(PlutoGEPlatform PRIVATE comctl32 dwmapi)
endif()

target_include_directories(PlutoGEPlatform PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)
