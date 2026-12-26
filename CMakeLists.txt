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
find_package(JPEG REQUIRED)
find_package(WebP CONFIG REQUIRED)
find_package(OpenEXR CONFIG REQUIRED)
find_package(OpenColorIO CONFIG REQUIRED)
find_package(directxtex CONFIG REQUIRED)
find_package(libavif CONFIG REQUIRED)
find_library(JXL_LIB NAMES jxl REQUIRED)
find_library(JXL_THREADS_LIB NAMES jxl_threads REQUIRED)
find_path(STB_INCLUDE_DIRS "stb_image.h" REQUIRED)

# --- resvg C-API (full SVG 1.1/2.0: clipPath, filter, mask, text, gradients) ---
set(RESVG_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/resvg/crates/c-api")
set(RESVG_LIB "${CMAKE_CURRENT_SOURCE_DIR}/third_party/resvg/target/release/resvg.dll.lib")
set(RESVG_DLL "${CMAKE_CURRENT_SOURCE_DIR}/third_party/resvg/target/release/resvg.dll")
if(EXISTS "${RESVG_LIB}" AND EXISTS "${RESVG_DLL}")
    set(VIEWEXER_HAS_RESVG TRUE)
else()
    set(VIEWEXER_HAS_RESVG FALSE)
endif()

# --- image-rs/image-png C-API (fast streaming PNG + APNG decoder) ---
set(IMAGE_PNG_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/crates/png_capi/include")
set(IMAGE_PNG_LIB "${CMAKE_CURRENT_SOURCE_DIR}/crates/png_capi/target/release/viewexer_png.dll.lib")
set(IMAGE_PNG_DLL "${CMAKE_CURRENT_SOURCE_DIR}/crates/png_capi/target/release/viewexer_png.dll")
if(EXISTS "${IMAGE_PNG_LIB}" AND EXISTS "${IMAGE_PNG_DLL}")
    set(VIEWEXER_HAS_IMAGE_PNG TRUE)
else()
    set(VIEWEXER_HAS_IMAGE_PNG FALSE)
endif()

# --- Precompile base HLSL shaders with fxc (avoids loading d3dcompiler_47.dll at startup) ---
find_program(FXC_EXE fxc REQUIRED)
set(SHADER_OUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated_shaders")
file(MAKE_DIRECTORY "${SHADER_OUT_DIR}")

function(compile_hlsl_header HLSL_FILE PROFILE VAR_NAME OUT_HEADER)
    add_custom_command(
        OUTPUT "${SHADER_OUT_DIR}/${OUT_HEADER}"
        COMMAND "${FXC_EXE}" /nologo /O3 /T ${PROFILE} /E main /Vn ${VAR_NAME} /Fh "${SHADER_OUT_DIR}/${OUT_HEADER}" "${CMAKE_CURRENT_SOURCE_DIR}/${HLSL_FILE}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${HLSL_FILE}"
        COMMENT "Compiling HLSL ${HLSL_FILE} -> ${OUT_HEADER}"
        VERBATIM
    )
endfunction()

compile_hlsl_header(src/shaders/quad_vs.hlsl  vs_5_0 g_quad_vs_bc  quad_vs_bc.h)
compile_hlsl_header(src/shaders/image_ps.hlsl ps_5_0 g_image_ps_bc image_ps_bc.h)
compile_hlsl_header(src/shaders/hud_ps.hlsl   ps_5_0 g_hud_ps_bc   hud_ps_bc.h)

# --- viewexer executable ---
add_executable(viewexer WIN32
    src/main.cpp
    src/file_assoc.cpp
    src/app.cpp
    src/window.cpp
    src/renderer.cpp
    src/image.cpp
    src/loader.cpp
    src/re_tex.cpp
    src/png_wuffs.c
    src/folder.cpp
    src/color_manager.cpp
    src/preloader.cpp
    src/hud.cpp
    src/viewexer.rc
    "${SHADER_OUT_DIR}/quad_vs_bc.h"
    "${SHADER_OUT_DIR}/image_ps_bc.h"
    "${SHADER_OUT_DIR}/hud_ps_bc.h"
)

target_include_directories(viewexer PRIVATE
    src
    "${SHADER_OUT_DIR}"
    third_party/bui/kit/extern/nanosvg
    third_party/bui/kit/extern/wuffs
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
    set_source_files_properties(src/png_wuffs.c PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
    target_link_options(viewexer PRIVATE
        /DELAYLOAD:OpenColorIO_2_6.dll
        /DELAYLOAD:OpenEXR-3_5.dll
        /DELAYLOAD:Iex-3_5.dll
        /DELAYLOAD:tiff.dll
        /DELAYLOAD:jpeg62.dll
        /DELAYLOAD:libwebp.dll
        /DELAYLOAD:avif.dll
        /DELAYLOAD:jxl.dll
        /DELAYLOAD:jxl_threads.dll
        /DELAYLOAD:d3dcompiler_47.dll
    )
endif()

target_link_libraries(viewexer PRIVATE
    bui::kit
    TIFF::TIFF
    JPEG::JPEG
    WebP::webp
    WebP::webpdemux
    OpenEXR::OpenEXR
    OpenColorIO::OpenColorIO
    Microsoft::DirectXTex
    avif
    ${JXL_LIB}
    ${JXL_THREADS_LIB}
    delayimp
    d3d11
    dxgi
    d3dcompiler
    dwmapi
    shlwapi
    shell32
    ole32
    oleaut32
    uuid
    comdlg32
    windowscodecs
)

if(VIEWEXER_HAS_RESVG)
    target_include_directories(viewexer PRIVATE "${RESVG_INCLUDE_DIR}")
    target_compile_definitions(viewexer PRIVATE VIEWEXER_HAS_RESVG=1)
    target_link_libraries(viewexer PRIVATE "${RESVG_LIB}")
    if(MSVC)
        target_link_options(viewexer PRIVATE /DELAYLOAD:resvg.dll)
    endif()
    add_custom_command(TARGET viewexer POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RESVG_DLL}" "$<TARGET_FILE_DIR:viewexer>/resvg.dll"
    )
endif()
if(VIEWEXER_HAS_IMAGE_PNG)
    target_include_directories(viewexer PRIVATE "${IMAGE_PNG_INCLUDE_DIR}")
    target_compile_definitions(viewexer PRIVATE VIEWEXER_HAS_IMAGE_PNG=1)
    target_link_libraries(viewexer PRIVATE "${IMAGE_PNG_LIB}")
    if(MSVC)
        target_link_options(viewexer PRIVATE /DELAYLOAD:viewexer_png.dll)
    endif()
    add_custom_command(TARGET viewexer POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${IMAGE_PNG_DLL}" "$<TARGET_FILE_DIR:viewexer>/viewexer_png.dll"
    )
endif()

# --- Engine verification test (EXR multi-layer + OCIO HLSL + Preloader) ---
add_executable(viewexer_engine_test
    tests/engine_test.cpp
    src/image.cpp
    src/loader.cpp
    src/re_tex.cpp
    src/png_wuffs.c
    src/color_manager.cpp
    src/preloader.cpp
    third_party/bui/kit/extern/nanosvg/blender_nanosvg.c
    third_party/bui/kit/extern/nanosvg/blender_raster.c
)
target_include_directories(viewexer_engine_test PRIVATE
    src
    third_party/bui/kit/extern/nanosvg
    third_party/bui/kit/extern/wuffs
    ${STB_INCLUDE_DIRS}
)
target_compile_definitions(viewexer_engine_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
if(MSVC)
    target_compile_options(viewexer_engine_test PRIVATE /W4 /utf-8 /permissive-)
endif()
target_link_libraries(viewexer_engine_test PRIVATE
    TIFF::TIFF
    JPEG::JPEG
    WebP::webp
    WebP::webpdemux
    OpenEXR::OpenEXR
    OpenColorIO::OpenColorIO
    Microsoft::DirectXTex
    avif
    ${JXL_LIB}
    ${JXL_THREADS_LIB}
    d3dcompiler
    ole32
    windowscodecs
)
if(VIEWEXER_HAS_RESVG)
    target_include_directories(viewexer_engine_test PRIVATE "${RESVG_INCLUDE_DIR}")
    target_compile_definitions(viewexer_engine_test PRIVATE VIEWEXER_HAS_RESVG=1)
    target_link_libraries(viewexer_engine_test PRIVATE "${RESVG_LIB}")
    add_custom_command(TARGET viewexer_engine_test POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RESVG_DLL}" "$<TARGET_FILE_DIR:viewexer_engine_test>/resvg.dll"
    )
endif()
if(VIEWEXER_HAS_IMAGE_PNG)
    target_include_directories(viewexer_engine_test PRIVATE "${IMAGE_PNG_INCLUDE_DIR}")
    target_compile_definitions(viewexer_engine_test PRIVATE VIEWEXER_HAS_IMAGE_PNG=1)
    target_link_libraries(viewexer_engine_test PRIVATE "${IMAGE_PNG_LIB}")
    add_custom_command(TARGET viewexer_engine_test POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${IMAGE_PNG_DLL}" "$<TARGET_FILE_DIR:viewexer_engine_test>/viewexer_png.dll"
    )
endif()

# --- GDeflate runtime DLL for RE Engine MHWilds/RE9 compressed .tex files ---
set(GDEFLATE_DLL "${CMAKE_CURRENT_SOURCE_DIR}/third_party/gdeflate/libGDeflate.dll")
if(EXISTS "${GDEFLATE_DLL}")
    add_custom_command(TARGET viewexer POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${GDEFLATE_DLL}" "$<TARGET_FILE_DIR:viewexer>/libGDeflate.dll"
    )
    add_custom_command(TARGET viewexer_engine_test POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${GDEFLATE_DLL}" "$<TARGET_FILE_DIR:viewexer_engine_test>/libGDeflate.dll"
    )
endif()
