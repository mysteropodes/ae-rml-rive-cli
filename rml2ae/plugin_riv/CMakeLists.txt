cmake_minimum_required(VERSION 3.20)
project(RivePlayer LANGUAGES CXX OBJCXX)
# macOS arm64 prototype. Dependencies outside the repository: the Adobe AE SDK (~/.cache/ae-plugin-deps/AfterEffectsSDK).
set(RV_DEPS "$ENV{HOME}/.cache/ae-plugin-deps")
set(AE_SDK "${RV_DEPS}/AfterEffectsSDK" CACHE PATH "After Effects SDK root (contains Examples/Headers)")
option(RV_CORE_ONLY "Build only the core module and rv_frame (no After Effects SDK needed)" OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_OSX_ARCHITECTURES arm64)
set(CMAKE_OSX_DEPLOYMENT_TARGET 12.0)

# ---- core: frames of a Rive source, no AE dependency
#   folder with rive.yaml -> the rive CLI command stream (RvCore.cpp)
#   .riv file             -> rive-runtime + Rive Renderer on Metal, in process (RvRive.mm), when the runtime is built:
#                            cd ~/.cache/ae-plugin-deps/rive-runtime/renderer && ../build/build_rive.sh ninja release --with_rive_tools --with_rive_scripting --with_rive_audio=external
set(RIVE_RT "${RV_DEPS}/rive-runtime" CACHE PATH "rive-runtime checkout")
set(RIVE_OUT "${RIVE_RT}/renderer/out/release")
add_library(rvcore STATIC src/RvCore.cpp src/RvImage.mm src/RvDialog.mm)
set_source_files_properties(src/RvImage.mm src/RvDialog.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")
target_include_directories(rvcore PUBLIC src)
target_link_libraries(rvcore PUBLIC "-framework AppKit" "-framework Foundation" "-framework CoreGraphics" "-framework ImageIO")
set_target_properties(rvcore PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(EXISTS "${RIVE_OUT}/librive_pls_renderer.a")
    file(GLOB RIVE_LUAU_INC "${RIVE_RT}/renderer/dependencies/*luau*/VM/include")
    file(GLOB RIVE_YOGA_INC "${RIVE_RT}/renderer/dependencies/*yoga*")
    add_library(rvrive STATIC src/RvRive.mm)
    # rive-runtime's own flags: its classes are built without RTTI or exceptions, with these feature defines
    target_compile_options(rvrive PRIVATE -fobjc-arc -fno-rtti -fno-exceptions -include rive_luau.hpp)
    target_compile_definitions(rvrive PRIVATE WITH_RIVE_TOOLS WITH_RIVE_TEXT RIVE_CANVAS RIVE_ORE ORE_BACKEND_METAL WITH_RIVE_SCRIPTING
        WITH_RIVE_SCRIPTING_LUAU WITH_RIVE_AUDIO EXTERNAL_RIVE_AUDIO_ENGINE WITH_RIVE_LAYOUT RELEASE NDEBUG RIVE_MACOSX YOGA_EXPORT=)
    target_include_directories(rvrive PRIVATE src "${RIVE_RT}/include" "${RIVE_RT}/renderer/include" "${RIVE_RT}/scripting"
        "${RIVE_RT}/dependencies" ${RIVE_LUAU_INC} ${RIVE_YOGA_INC})
    set_target_properties(rvrive PROPERTIES POSITION_INDEPENDENT_CODE ON)
    set(RIVE_LIBS rive_pls_renderer rive luau_vm luau_compiler rive_harfbuzz rive_sheenbidi rive_yoga miniaudio rive_decoders libpng libjpeg libwebp zlib)
    foreach(l ${RIVE_LIBS})
        target_link_libraries(rvrive PUBLIC "${RIVE_OUT}/lib${l}.a")
    endforeach()
    target_link_libraries(rvrive PUBLIC "-framework Metal" "-framework QuartzCore" "-framework Cocoa" "-framework IOKit" "-framework OpenGL"
        "-framework CoreText" "-framework AudioToolbox" "-framework CoreAudio" "-framework AVFoundation" "-framework CoreMedia" "-flto=full")
    target_compile_definitions(rvcore PRIVATE RV_WITH_RUNTIME)
    target_link_libraries(rvcore PUBLIC rvrive)
    message(STATUS "Rive Player: .riv files through rive-runtime (${RIVE_OUT})")
else()
    message(STATUS "Rive Player: rive-runtime not built, CLI projects only")
endif()

add_executable(rv_frame tools/rv_frame.cpp)
target_link_libraries(rv_frame PRIVATE rvcore)

if(RV_CORE_ONLY)
    return()
endif()

# ---- the After Effects plugin
set(AE_SDK_HEADERS "${AE_SDK}/Examples/Headers")
set(AE_SDK_UTIL "${AE_SDK}/Examples/Util")
if(NOT EXISTS "${AE_SDK_HEADERS}/AE_Effect.h")
    message(FATAL_ERROR "AE SDK not found at ${AE_SDK} (expected ${AE_SDK_HEADERS}/AE_Effect.h)")
endif()
set(AE_SDK_INCLUDES "${AE_SDK_HEADERS}" "${AE_SDK_HEADERS}/SP" "${AE_SDK_UTIL}" "${AE_SDK_HEADERS}/adobesdk")

add_executable(flagcheck src/flagcheck.cpp)
target_include_directories(flagcheck PRIVATE src ${AE_SDK_INCLUDES})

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
    MACOSX_BUNDLE_SHORT_VERSION_STRING "0.1.0"
    MACOSX_BUNDLE_BUNDLE_VERSION "1")
target_link_libraries(RivePlayer PRIVATE rvcore)
target_include_directories(RivePlayer PRIVATE src ${AE_SDK_INCLUDES})
