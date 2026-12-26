# Optional display/audio/voice bundle. Core builds never enter here.
set(MUSE_COMPONENT_ROOT ${CMAKE_CURRENT_LIST_DIR})
get_filename_component(MUSE_PROJECT_ROOT "${MUSE_COMPONENT_ROOT}/../.." ABSOLUTE)
target_sources(app PRIVATE
    ${MUSE_COMPONENT_ROOT}/muse_media.c
    ${MUSE_COMPONENT_ROOT}/muse_media_commands.c
    ${MUSE_COMPONENT_ROOT}/muse_audio.c
    ${MUSE_COMPONENT_ROOT}/muse_resample.c
    ${MUSE_COMPONENT_ROOT}/muse_display.c
    ${MUSE_COMPONENT_ROOT}/muse_chat.cpp
    ${MUSE_COMPONENT_ROOT}/muse_voice_wav.c
    ${MUSE_COMPONENT_ROOT}/muse_input.c
    ${MUSE_PROJECT_ROOT}/assets/fonts/font.c
    ${MUSE_PROJECT_ROOT}/assets/fonts/muse_font_cjk.c
    ${MUSE_PROJECT_ROOT}/assets/fonts/muse_font_decode.c)
if(CHIP STREQUAL "bl616cl")
    if(NOT BOARD STREQUAL "bl616cl_ave_v10")
        message(FATAL_ERROR "BL616CL media requires BOARD=bl616cl_ave_v10")
    endif()
    target_sources(app PRIVATE
        ${MUSE_COMPONENT_ROOT}/boards/board_bl616cl_ave_v10/board_bl616cl_ave_v10.c
        ${BL_SDK_BASE}/bsp/common/lcd/mipi_dbi/bl_mipi_dbi.c
        ${BL_SDK_BASE}/bsp/common/lcd/mipi_dbi/st7796_dbi.c)
    sdk_add_include_directories(${MUSE_COMPONENT_ROOT}/boards/board_bl616cl_ave_v10
        ${BL_SDK_BASE}/bsp/common/lcd
        ${BL_SDK_BASE}/bsp/common/lcd/mipi_dbi)
else()
    target_sources(app PRIVATE
        ${MUSE_COMPONENT_ROOT}/boards/board_bl618dgdk.c
        ${MUSE_COMPONENT_ROOT}/boards/board_bl618dgdk_gpio.c
        ${MUSE_PROJECT_ROOT}/drivers/display/mipi_dsi/mipi_dsi_v2.c
        ${MUSE_PROJECT_ROOT}/drivers/display/mipi_dsi/ek79007_wks70wsv114_dsi.c)
endif()
sdk_add_include_directories(${MUSE_COMPONENT_ROOT} ${MUSE_COMPONENT_ROOT}/boards
    ${MUSE_PROJECT_ROOT}/drivers/audio/player ${MUSE_PROJECT_ROOT}/drivers/display
    ${MUSE_PROJECT_ROOT}/drivers/display/mipi_dsi ${MUSE_PROJECT_ROOT}/assets/fonts)
set(MUSE_MINIMP3_ROOT "$ENV{MUSE_MINIMP3_ROOT}" CACHE PATH "Optional media MP3 decoder source")
if(NOT MUSE_MINIMP3_ROOT)
    set(MUSE_MINIMP3_ROOT "${MUSE_SDK_ROOT}/esp32/components/minimp3"
        CACHE PATH "Optional media MP3 decoder source" FORCE)
endif()
if(NOT EXISTS "${MUSE_MINIMP3_ROOT}/src/minimp3.c")
    message(FATAL_ERROR "Media profile requires MUSE_MINIMP3_ROOT; see MEDIA.md")
endif()
target_sources(app PRIVATE ${MUSE_MINIMP3_ROOT}/src/minimp3.c)
sdk_add_include_directories(${MUSE_MINIMP3_ROOT}/include)
if(CONFIG_MUSE_LOCAL_TTS)
    target_sources(app PRIVATE ${MUSE_COMPONENT_ROOT}/muse_tts.c)
endif()
# Replace only the SDK shared player, retaining its codec implementation/API.
get_target_property(MUSE_SOURCES app SOURCES)
set(MUSE_REPLACED_SOURCES)
set(MUSE_PLAYER_REPLACEMENTS 0)
foreach(MUSE_SOURCE ${MUSE_SOURCES})
    if(MUSE_SOURCE MATCHES "audio_player/wave_player\\.c$")
        list(APPEND MUSE_REPLACED_SOURCES ${MUSE_PROJECT_ROOT}/drivers/audio/player/wave_player.c)
        math(EXPR MUSE_PLAYER_REPLACEMENTS "${MUSE_PLAYER_REPLACEMENTS} + 1")
    else()
        list(APPEND MUSE_REPLACED_SOURCES ${MUSE_SOURCE})
    endif()
endforeach()
if(NOT MUSE_PLAYER_REPLACEMENTS EQUAL 1)
    message(FATAL_ERROR "Media profile requires exactly one SDK wave player")
endif()
set_property(TARGET app PROPERTY SOURCES ${MUSE_REPLACED_SOURCES})
