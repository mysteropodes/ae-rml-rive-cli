cmake_minimum_required(VERSION 3.20)
if(APPLE)
    project(RivePlayer LANGUAGES CXX OBJCXX)
else()
    project(RivePlayer LANGUAGES CXX)
endif()
if(WIN32)
    enable_language(RC)
endif()
# macOS arm64 and Windows x64. Dependencies live outside the repository (see build.sh / build.ps1): the Adobe AE SDK
# (your own download) and a rive-runtime checkout built with scripting.
if(WIN32)
    file(TO_CMAKE_PATH "$ENV{LOCALAPPDATA}/ae-plugin-deps" RV_DEPS)
else()
    set(RV_DEPS "$ENV{HOME}/.cache/ae-plugin-deps")
endif()
set(AE_SDK "${RV_DEPS}/AfterEffectsSDK" CACHE PATH "After Effects SDK root (contains Examples/Headers)")
option(RV_CORE_ONLY "Build only the core module and rv_frame (no After Effects SDK needed)" OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(APPLE)
    set(CMAKE_OSX_ARCHITECTURES arm64)
    set(CMAKE_OSX_DEPLOYMENT_TARGET 12.0)
endif()
if(MSVC)
    # sources are UTF-8; windows.h must not define min/max over std::min/max; rive-runtime is built with the static
    # C runtime (/MT), and so is everything that links it
    add_compile_options(/utf-8 /W3)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
endif()

# ---- core: frames of a Rive source, no AE dependency
#   folder with rive.yaml -> the rive CLI command stream (RvCore.cpp)
#   .riv file             -> rive-runtime + Rive Renderer in process (RvRiveSource.inl; Metal: RvRive.mm,
#                            Direct3D 11: RvRive_d3d11.cpp), when the runtime is built:
#     cd <deps>/rive-runtime/renderer
#     macOS:   ../build/build_rive.sh ninja release --with_rive_tools --with_rive_scripting --with_rive_audio=external
#     Windows: ../build/build_rive.sh release --no-lto --with_rive_tools --with_rive_scripting --with_rive_audio=external   (Git Bash)
set(RIVE_RT "${RV_DEPS}/rive-runtime" CACHE PATH "rive-runtime checkout")
set(RIVE_OUT "${RIVE_RT}/renderer/out/release")
if(APPLE)
    add_library(rvcore STATIC src/RvCore.cpp src/RvImage.mm src/RvDialog.mm)
    set_source_files_properties(src/RvImage.mm src/RvDialog.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")
    target_link_libraries(rvcore PUBLIC "-framework AppKit" "-framework Foundation" "-framework CoreGraphics" "-framework ImageIO")
elseif(WIN32)
    add_library(rvcore STATIC src/RvCore.cpp src/RvImage_win.cpp src/RvDialog_win.cpp)
    target_link_libraries(rvcore PUBLIC ole32 shell32 windowscodecs uuid)
else()
    message(FATAL_ERROR "Rive Player builds on macOS and Windows")
endif()
target_include_directories(rvcore PUBLIC src)
set_target_properties(rvcore PROPERTIES POSITION_INDEPENDENT_CODE ON)

# rive-runtime's feature defines: the reader must see the classes exactly as the libraries were compiled
set(RIVE_DEFINES WITH_RIVE_TOOLS WITH_RIVE_TEXT RIVE_CANVAS RIVE_ORE WITH_RIVE_SCRIPTING WITH_RIVE_SCRIPTING_LUAU WITH_RIVE_AUDIO
    EXTERNAL_RIVE_AUDIO_ENGINE WITH_RIVE_LAYOUT RELEASE NDEBUG YOGA_EXPORT=)
file(GLOB RIVE_LUAU_INC "${RIVE_RT}/renderer/dependencies/*luau*/VM/include")
file(GLOB RIVE_YOGA_INC "${RIVE_RT}/renderer/dependencies/*yoga*")
set(RIVE_INCLUDES "${RIVE_RT}/include" "${RIVE_RT}/renderer/include" "${RIVE_RT}/scripting" "${RIVE_RT}/dependencies" ${RIVE_LUAU_INC} ${RIVE_YOGA_INC})
set(RV_HAVE_RUNTIME OFF)
if(APPLE AND EXISTS "${RIVE_OUT}/librive_pls_renderer.a")
    set(RV_HAVE_RUNTIME ON)
    add_library(rvrive STATIC src/RvRive.mm)
    # rive-runtime's own flags: its classes are built without RTTI or exceptions
    target_compile_options(rvrive PRIVATE -fobjc-arc -fno-rtti -fno-exceptions -include rive_luau.hpp)
    target_compile_definitions(rvrive PRIVATE ${RIVE_DEFINES} ORE_BACKEND_METAL RIVE_MACOSX)
    set(RIVE_LIBS rive_pls_renderer rive luau_vm luau_compiler rive_harfbuzz rive_sheenbidi rive_yoga miniaudio rive_decoders libpng libjpeg libwebp zlib)
    foreach(l ${RIVE_LIBS})
        target_link_libraries(rvrive PUBLIC "${RIVE_OUT}/lib${l}.a")
    endforeach()
    target_link_libraries(rvrive PUBLIC "-framework Metal" "-framework QuartzCore" "-framework Cocoa" "-framework IOKit" "-framework OpenGL"
        "-framework CoreText" "-framework AudioToolbox" "-framework CoreAudio" "-framework AVFoundation" "-framework CoreMedia" "-flto=full")
elseif(WIN32)
    # the static libraries of the runtime build, wherever premake put them under out/release
    file(GLOB_RECURSE RV_PLS_LIB "${RIVE_OUT}/rive_pls_renderer.lib" "${RIVE_OUT}/librive_pls_renderer.a")
    if(RV_PLS_LIB)
        set(RV_HAVE_RUNTIME ON)
        list(GET RV_PLS_LIB 0 RV_PLS_LIB)
        get_filename_component(RV_LIBDIR "${RV_PLS_LIB}" DIRECTORY)
        file(GLOB RV_ALL_LIBS "${RV_LIBDIR}/*.lib" "${RV_LIBDIR}/*.a")
        list(FILTER RV_ALL_LIBS EXCLUDE REGEX "glfw|path_fiddle|imgui|catch|test")
        add_library(rvrive STATIC src/RvRive_d3d11.cpp)
        # as the runtime: no RTTI, C++20 (its headers use designated initializers), its Luau config forced in
        set_target_properties(rvrive PROPERTIES CXX_STANDARD 20)
        target_compile_options(rvrive PRIVATE /GR- /FIrive_luau.hpp /wd4244 /wd4267 /wd4996 /wd4100 /wd4201)
        target_compile_definitions(rvrive PRIVATE ${RIVE_DEFINES} ORE_BACKEND_D3D11 ORE_BACKEND_D3D12 RIVE_WINDOWS _USE_MATH_DEFINES
            _SILENCE_ALL_CXX20_DEPRECATION_WARNINGS _SILENCE_CXX20_IS_POD_DEPRECATION_WARNING)
        # each library twice: static libraries that refer to one another resolve whatever their order
        target_link_libraries(rvrive PUBLIC ${RV_ALL_LIBS} ${RV_ALL_LIBS} d3d11 d3d12 dxgi dxguid d3dcompiler ole32 oleaut32 uuid winmm version
            shlwapi bcrypt ws2_32 user32 gdi32 advapi32)
    endif()
endif()
if(RV_HAVE_RUNTIME)
    target_include_directories(rvrive PRIVATE src ${RIVE_INCLUDES})
    set_target_properties(rvrive PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_compile_definitions(rvcore PRIVATE RV_WITH_RUNTIME)
    target_link_libraries(rvcore PUBLIC rvrive)
    message(STATUS "Rive Player: .riv files through rive-runtime (${RIVE_OUT})")
else()
    message(STATUS "Rive Player: rive-runtime not built, CLI projects only")
endif()

add_executable(rv_frame tools/rv_frame.cpp)
target_link_libraries(rv_frame PRIVATE rvcore)

# the live preview window driven by the Rive Player Live panel (macOS)
if(APPLE)
    add_executable(rv_live tools/rv_live.mm)
    set_source_files_properties(tools/rv_live.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")
    target_link_libraries(rv_live PRIVATE rvcore "-framework Cocoa" "-framework QuartzCore")
endif()

if(RV_CORE_ONLY)
    return()
endif()

# ---- the After Effects plugin
set(AE_SDK_HEADERS "${AE_SDK}/Examples/Headers")
set(AE_SDK_UTIL "${AE_SDK}/Examples/Util")
set(AE_SDK_RESOURCES "${AE_SDK}/Examples/Resources")
if(NOT EXISTS "${AE_SDK_HEADERS}/AE_Effect.h")
    message(FATAL_ERROR "AE SDK not found at ${AE_SDK} (expected ${AE_SDK_HEADERS}/AE_Effect.h)")
endif()
set(AE_SDK_INCLUDES "${AE_SDK_HEADERS}" "${AE_SDK_HEADERS}/SP" "${AE_SDK_UTIL}" "${AE_SDK_HEADERS}/adobesdk")

# flagcheck: host tool that prints the PiPL constants derived from RivePlayer.h
add_executable(flagcheck src/flagcheck.cpp)
target_include_directories(flagcheck PRIVATE src ${AE_SDK_INCLUDES})

if(APPLE)
    add_library(RivePlayer MODULE src/RivePlayer.cpp)
    target_compile_options(RivePlayer PRIVATE -fvisibility=hidden -Wall -Wno-unused-parameter)
    target_link_options(RivePlayer PRIVATE "-Wl,-exported_symbols_list,${CMAKE_CURRENT_SOURCE_DIR}/src/exports.txt" "-Wl,-dead_strip")
    set_target_properties(RivePlayer PROPERTIES
        BUNDLE TRUE
        BUNDLE_EXTENSION "plugin"
        OUTPUT_NAME "RivePlayer"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in"
        MACOSX_BUNDLE_EXECUTABLE_NAME "RivePlayer"
        MACOSX_BUNDLE_BUNDLE_NAME "RivePlayer"
        MACOSX_BUNDLE_GUI_IDENTIFIER "app.rive.aftereffects.RivePlayer"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "0.1.1"
        MACOSX_BUNDLE_BUNDLE_VERSION "2")
else()
    # PiPL: RivePlayerPiPL.r.in + the flags printed by flagcheck -> the SDK's cl /EP -> PiPLTool -> cl /EP chain -> .rc
    find_program(PIPLTOOL NAMES PiPLtool PiPLTool HINTS "${AE_SDK_RESOURCES}" NO_DEFAULT_PATH REQUIRED)
    set(PIPL_RC "${CMAKE_CURRENT_BINARY_DIR}/RivePlayerPiPL.rc")
    add_custom_command(OUTPUT "${PIPL_RC}"
        COMMAND "${CMAKE_COMMAND}"
            "-DFLAGCHECK=$<TARGET_FILE:flagcheck>" "-DTEMPLATE=${CMAKE_CURRENT_SOURCE_DIR}/src/RivePlayerPiPL.r.in"
            "-DCL=${CMAKE_CXX_COMPILER}" "-DPIPLTOOL=${PIPLTOOL}" "-DINCLUDES=${AE_SDK_INCLUDES};${AE_SDK_RESOURCES}"
            "-DWORK=${CMAKE_CURRENT_BINARY_DIR}" "-DOUT=${PIPL_RC}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/pipl_win.cmake"
        DEPENDS flagcheck src/RivePlayerPiPL.r.in src/RivePlayer.h pipl_win.cmake
        COMMENT "PiPL resource (RivePlayerPiPL.rc)")
    add_library(RivePlayer MODULE src/RivePlayer.cpp "${PIPL_RC}")
    # EffectMain / PluginDataEntryFunction2 are exported by the SDK's DllExport (__declspec(dllexport))
    set_target_properties(RivePlayer PROPERTIES OUTPUT_NAME "RivePlayer" SUFFIX ".aex" PREFIX "")
endif()
target_link_libraries(RivePlayer PRIVATE rvcore)
target_include_directories(RivePlayer PRIVATE src ${AE_SDK_INCLUDES})
