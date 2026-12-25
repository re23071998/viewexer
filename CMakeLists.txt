cmake_minimum_required(VERSION 3.24)
project(viewexer VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# --- Lean BUI (bui::kit) subproject ---
set(BUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUI_BUILD_PYTHON_BINDINGS OFF CACHE BOOL "" FORCE)
set(BUI_BUILD_LUA_BINDINGS OFF CACHE BOOL "" FORCE)
set(BUI_BUILD_QT_BACKEND OFF CACHE BOOL "" FORCE)
set(BUI_BUILD_CSHARP_BINDINGS OFF CACHE BOOL "" FORCE)
set(BUI_BUILD_IMGUI OFF CACHE BOOL "" FORCE)
set(BUI_GPU OFF CACHE BOOL "" FORCE)
set(BUI_VIDEO OFF CACHE BOOL "" FORCE)
set(BUI_SHELL OFF CACHE BOOL "" FORCE)
set(BUI_FILEBROWSER OFF CACHE BOOL "" FORCE)
set(BUI_A11Y OFF CACHE BOOL "" FORCE)
set(BUI_IMAGE_PNG OFF CACHE BOOL "" FORCE)
set(BUI_IMAGE_GIF OFF CACHE BOOL "" FORCE)
set(BUI_IMAGE_BMP OFF CACHE BOOL "" FORCE)
set(BUI_IMAGE_TGA OFF CACHE BOOL "" FORCE)
set(BUI_IMAGE_QOI OFF CACHE BOOL "" FORCE)
set(BUI_IMAGE_JPEG OFF CACHE BOOL "" FORCE)
set(BUI_IMAGE_WEBP OFF CACHE BOOL "" FORCE)
set(BUI_IMAGE_HDR OFF CACHE BOOL "" FORCE)
set(BUI_IMAGE_PNM OFF CACHE BOOL "" FORCE)
set(BUI_IMAGE_TIFF OFF CACHE BOOL "" FORCE)
set(BUI_IMAGE_EXR OFF CACHE BOOL "" FORCE)
set(BUI_IMAGE_AVIF OFF CACHE BOOL "" FORCE)
set(BUI_IMAGE_JXL OFF CACHE BOOL "" FORCE)
set(BUI_IMAGE_HEIC OFF CACHE BOOL "" FORCE)

add_subdirectory(third_party/bui EXCLUDE_FROM_ALL)

# --- vcpkg dependencies ---
find_package(TIFF REQUIRED)
find_package(WebP CONFIG REQUIRED)
find_package(OpenEXR CONFIG REQUIRED)
find_package(OpenColorIO CONFIG REQUIRED)
find_path(STB_INCLUDE_DIRS "stb_image.h" REQUIRED)

# --- viewexer executable ---
add_executable(viewexer WIN32
    src/main.cpp
    src/app.cpp
    src/window.cpp
    src/renderer.cpp
    src/image.cpp
    src/loader.cpp
    src/folder.cpp
    src/color_manager.cpp
    src/preloader.cpp
    src/hud.cpp
)

target_include_directories(viewexer PRIVATE
    src
    ${STB_INCLUDE_DIRS}
)

target_compile_definitions(viewexer PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)

if(MSVC)
    target_compile_options(viewexer PRIVATE /W4 /utf-8 /permissive-)
    target_link_options(viewexer PRIVATE
        /DELAYLOAD:OpenColorIO_2_6.dll
        /DELAYLOAD:OpenEXR-3_5.dll
        /DELAYLOAD:Iex-3_5.dll
        /DELAYLOAD:tiff.dll
        /DELAYLOAD:libwebp.dll
    )
endif()

target_link_libraries(viewexer PRIVATE
    bui::kit
    TIFF::TIFF
    WebP::webp
    OpenEXR::OpenEXR
    OpenColorIO::OpenColorIO
    delayimp
    d3d11
    dxgi
    d3dcompiler
    dwmapi
    shlwapi
    shell32
    ole32
    comdlg32
)

# --- Engine verification test (EXR multi-layer + OCIO HLSL + Preloader) ---
add_executable(viewexer_engine_test
    tests/engine_test.cpp
    src/image.cpp
    src/loader.cpp
    src/color_manager.cpp
    src/preloader.cpp
)
target_include_directories(viewexer_engine_test PRIVATE src ${STB_INCLUDE_DIRS})
target_compile_definitions(viewexer_engine_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
if(MSVC)
    target_compile_options(viewexer_engine_test PRIVATE /W4 /utf-8 /permissive-)
endif()
target_link_libraries(viewexer_engine_test PRIVATE
    TIFF::TIFF
    WebP::webp
    OpenEXR::OpenEXR
    OpenColorIO::OpenColorIO
    d3dcompiler
)
