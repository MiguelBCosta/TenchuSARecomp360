cmake_minimum_required(VERSION 3.16)
project(TenchuSARecomp360 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(TARGET_XBOX360 "Build for Xbox 360 RGH using xenosworks/xsdk" OFF)
option(XENON_USE_SDL3 "Use SDL3-xenon in Xbox 360 PAL" OFF)
option(ENABLE_XBOX_BUTTON_TEXTURES "Replace PlayStation button icon textures with Xbox 360 button prompts at runtime" ON)
option(TENCHU_DEBUG_MENU "Developer debug menu (immortal, one-hit-kill); open with L1+R1+SELECT" ON)
option(TENCHU_MOD_3D_ITEMS "Draw pickups as 3D models instead of the original flat icons" OFF)
option(TENCHU_MOD_HD_TEXT "Redraw text pictures with a high resolution font (Xbox 360: briefings and item descriptions)" OFF)
option(TENCHU_MOD_TEXTURE_PACK "Save the game's textures and replace them with files from mods (Xbox 360)" OFF)
option(TENCHU_MOD_PBR "Experimental: normal maps and lanterns on the scenery (Xbox 360; turns the texture pack on)" OFF)
if(TENCHU_MOD_PBR)
    set(TENCHU_MOD_TEXTURE_PACK ON)
endif()
set(TENCHU_BIN "" CACHE FILEPATH "Optional path to Tenchu (USA v1.1) .bin for Xbox button patch verification")

# Portable PS1 Runtime
set(RUNTIME_SOURCES
    runtime/cpu/psx_mem.cpp
    runtime/bios/psx_bios.cpp
    runtime/gpu/psx_gpu.cpp
    runtime/gpu/psx_hd_ui.cpp
    runtime/gpu/psx_texpack.cpp
    runtime/gpu/psx_pbr.cpp
    runtime/debug/tenchu_debug.cpp
    runtime/gte/psx_gte.cpp
    runtime/gte/psx_pgxp.cpp
    runtime/mdec/psx_mdec.cpp
    runtime/cdrom/psx_cdrom.cpp
    runtime/spu/psx_spu.cpp
    runtime/memcard/psx_memcard.cpp
)

if(TARGET_XBOX360 OR XSDK)
    set(PSX_OPT_FLAG -O1)
    set(PSX_MOD_OPT_FLAG -O1)
    set(PSX_X360_APP_OPT_FLAG -O2)
else()
    set(PSX_OPT_FLAG -O2)
    set(PSX_MOD_OPT_FLAG -O2)
endif()

add_library(psx_runtime STATIC ${RUNTIME_SOURCES})
target_include_directories(psx_runtime PUBLIC
    ${CMAKE_SOURCE_DIR}/runtime
    ${CMAKE_SOURCE_DIR}/generated
)
target_compile_options(psx_runtime PRIVATE ${PSX_OPT_FLAG} -Wall -Wextra -Wno-unused-parameter)

# ---------------------------------------------------------------------------
# Xbox 360 button texture replacement assets (integrated into build pipeline)
# ---------------------------------------------------------------------------
if(ENABLE_XBOX_BUTTON_TEXTURES)
    target_compile_definitions(psx_runtime PUBLIC ENABLE_XBOX_BUTTON_TEXTURES=1)

    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_FOUND)
        set(XBOX_BTN_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/gen_xbox_buttons")
        set(XBOX_BTN_ASSETS_H "${XBOX_BTN_GEN_DIR}/xbox_button_assets.h")
        set(XBOX_BTN_PATCHES_INC "${XBOX_BTN_GEN_DIR}/button_patches.inc")

        add_custom_command(
            OUTPUT "${XBOX_BTN_ASSETS_H}"
            COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/tools/gen_xbox_buttons.py"
                    --out "${XBOX_BTN_ASSETS_H}"
            DEPENDS
                "${CMAKE_SOURCE_DIR}/tools/gen_xbox_buttons.py"
            COMMENT "Generating Xbox 360 button sprite assets"
            VERBATIM
        )

        set(XBOX_BTN_PATCH_ARGS --out "${XBOX_BTN_PATCHES_INC}")
        set(XBOX_BTN_PATCH_DEPS
            "${CMAKE_SOURCE_DIR}/tools/gen_button_patches.py"
            "${CMAKE_SOURCE_DIR}/tools/gen_xbox_buttons.py"
            "${CMAKE_SOURCE_DIR}/tools/tenchu_vol.py"
        )
        if(TENCHU_BIN AND EXISTS "${TENCHU_BIN}")
            list(APPEND XBOX_BTN_PATCH_ARGS --bin "${TENCHU_BIN}")
            list(APPEND XBOX_BTN_PATCH_DEPS "${TENCHU_BIN}")
        endif()

        add_custom_command(
            OUTPUT "${XBOX_BTN_PATCHES_INC}"
            COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/tools/gen_button_patches.py"
                    ${XBOX_BTN_PATCH_ARGS}
            DEPENDS ${XBOX_BTN_PATCH_DEPS}
            COMMENT "Generating Tenchu Xbox 360 button patch table"
            VERBATIM
        )

        add_custom_target(tenchu_xbox_button_assets DEPENDS "${XBOX_BTN_ASSETS_H}" "${XBOX_BTN_PATCHES_INC}")
        add_dependencies(psx_runtime tenchu_xbox_button_assets)

        target_compile_definitions(psx_runtime PUBLIC
            XBOX_BUTTON_GEN_HEADER="${XBOX_BTN_ASSETS_H}"
            XBOX_BUTTON_GEN_PATCHES="${XBOX_BTN_PATCHES_INC}"
        )
    else()
        message(STATUS "Python3 not found: using checked-in runtime/gpu/xbox_button_assets.h & button_patches.inc")
    endif()
else()
    target_compile_definitions(psx_runtime PUBLIC ENABLE_XBOX_BUTTON_TEXTURES=0)
endif()

if(TENCHU_DEBUG_MENU)
    target_compile_definitions(psx_runtime PUBLIC TENCHU_DEBUG_MENU=1)
else()
    target_compile_definitions(psx_runtime PUBLIC TENCHU_DEBUG_MENU=0)
endif()

if(TENCHU_MOD_HD_TEXT)
    target_compile_definitions(psx_runtime PUBLIC TENCHU_MOD_HD_TEXT=1)
else()
    target_compile_definitions(psx_runtime PUBLIC TENCHU_MOD_HD_TEXT=0)
endif()

if(TENCHU_MOD_TEXTURE_PACK)
    target_compile_definitions(psx_runtime PUBLIC TENCHU_MOD_TEXTURE_PACK=1)
else()
    target_compile_definitions(psx_runtime PUBLIC TENCHU_MOD_TEXTURE_PACK=0)
endif()

if(TENCHU_MOD_PBR)
    target_compile_definitions(psx_runtime PUBLIC TENCHU_MOD_PBR=1)
else()
    target_compile_definitions(psx_runtime PUBLIC TENCHU_MOD_PBR=0)
endif()

if(TENCHU_MOD_3D_ITEMS AND NOT EXISTS "${CMAKE_SOURCE_DIR}/runtime/mods/items_3d_data.inc")
    message(FATAL_ERROR "TENCHU_MOD_3D_ITEMS needs runtime/mods/items_3d_data.inc (3D models), which is not distributed.")
endif()
if(TENCHU_MOD_3D_ITEMS)
    target_compile_definitions(psx_runtime PUBLIC TENCHU_MOD_3D_ITEMS=1)
else()
    target_compile_definitions(psx_runtime PUBLIC TENCHU_MOD_3D_ITEMS=0)
endif()

# Generated recompiled modules (sharded C++)
file(GLOB GENERATED_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/generated/mod_slus_*.cpp"
    "${CMAKE_SOURCE_DIR}/generated/mod_run_*.cpp"
    "${CMAKE_SOURCE_DIR}/generated/mod_menu_*.cpp"
    "${CMAKE_SOURCE_DIR}/generated/mod_main_*.cpp"
    "${CMAKE_SOURCE_DIR}/generated/mod_ending_*.cpp"
)

add_library(tenchu_recomp_mods STATIC
    ${GENERATED_SOURCES}
    runtime/mods/tenchu_enhancements.cpp
    runtime/mods/native_loader.cpp
    runtime/mods/native_xa.cpp
    runtime/mods/native_video.cpp
    runtime/mods/native_libcd.cpp
    runtime/mods/native_pad.cpp
    runtime/mods/native_briefing.cpp
)
target_link_libraries(tenchu_recomp_mods PUBLIC psx_runtime)
target_compile_options(tenchu_recomp_mods PRIVATE ${PSX_MOD_OPT_FLAG} -Wno-unused-label -Wno-unused-variable -Wno-parentheses)

if(TARGET_XBOX360 OR XSDK)
    target_compile_definitions(psx_runtime PUBLIC PSX_BIG_ENDIAN=1)
    target_compile_definitions(tenchu_recomp_mods PUBLIC PSX_BIG_ENDIAN=1)

    add_executable(tenchu360
        runtime/main.cpp
        runtime/platform/xbox360/pal_xbox360.cpp
        runtime/platform/xbox360/xenos_psx_renderer.cpp
    )
    target_compile_definitions(tenchu360 PRIVATE TARGET_XBOX360=1 PSX_BIG_ENDIAN=1)
    target_compile_options(tenchu360 PRIVATE ${PSX_X360_APP_OPT_FLAG})
    if(XENON_USE_SDL3)
        target_compile_definitions(tenchu360 PRIVATE XENON_USE_SDL3=1)
    endif()
    target_link_libraries(tenchu360 PRIVATE tenchu_recomp_mods psx_runtime)

    if(COMMAND xsdk_add_xex)
        xsdk_add_xex(tenchu360
            TITLE_ID 0x544E4331
            NAME "Tenchu: Stealth Assassins"
            VERSION 1.0.0.0)
    endif()
else()
    add_executable(tenchu_pc
        runtime/main.cpp
        runtime/platform/pc_win32/pal_win32.cpp
    )
    target_link_libraries(tenchu_pc PRIVATE tenchu_recomp_mods psx_runtime)
    if(MINGW)
        target_link_options(tenchu_pc PRIVATE -static) # runs outside the toolchain folder
    endif()
    if(WIN32)
        target_link_libraries(tenchu_pc PRIVATE gdi32 user32 winmm)
    endif()

    # Unit tests (native endian + simulated Big-Endian PowerPC verification!)
    add_executable(test_runtime tests/test_runtime.cpp runtime/platform/pc_win32/pal_win32.cpp)
    target_link_libraries(test_runtime PRIVATE psx_runtime)
    if(WIN32)
        target_link_libraries(test_runtime PRIVATE gdi32 user32 winmm)
    endif()

    add_executable(test_runtime_be tests/test_runtime.cpp runtime/platform/pc_win32/pal_win32.cpp)
    target_compile_definitions(test_runtime_be PRIVATE PSX_SIMULATE_BIG_ENDIAN=1)
    target_link_libraries(test_runtime_be PRIVATE psx_runtime)
    if(WIN32)
        target_link_libraries(test_runtime_be PRIVATE gdi32 user32 winmm)
    endif()
endif()
