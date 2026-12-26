cmake_minimum_required(VERSION 3.15)
find_package(bouffalo_sdk REQUIRED HINTS $ENV{BL_SDK_BASE})
set(MUSE_SDK_ROOT "$ENV{MUSE_SDK_ROOT}" CACHE PATH "External Muse gadget SDK checkout")
if(NOT MUSE_SDK_ROOT)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../esp32/components/noise_core/src/ClientSession.cpp")
    get_filename_component(MUSE_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
  else()
    get_filename_component(MUSE_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../muse-gadget-sdk" ABSOLUTE)
  endif()
endif()
set(NOISE_CORE ${MUSE_SDK_ROOT}/esp32/components/noise_core)
if(NOT EXISTS "${NOISE_CORE}/src/ClientSession.cpp")
  message(FATAL_ERROR "Set MUSE_SDK_ROOT to a Muse SDK checkout with Noise core")
endif()
# The core profile has no media sources or decoder/model dependency.
target_sources(app PRIVATE
  port/muse_http.cpp port/muse_platform.c port/muse_json.c port/muse_ble.c port/muse_noise.cpp port/muse_cloud.c
  port/muse_tls_memory.c
  port/muse_commands.c port/muse_control.c port/muse_pairing_button.c
  port/link_pairing.c port/pairing_transcript.c port/pairing_signer_policy.c
  port/MbedtlsCryptoBackend.cpp
  ${NOISE_CORE}/src/ClientSession.cpp ${NOISE_CORE}/src/InitiatorHandshake.cpp
  ${NOISE_CORE}/src/DeviceAuthInitiator.cpp ${NOISE_CORE}/src/PrivateAuth.cpp
  ${NOISE_CORE}/src/ServiceCodec.cpp ${NOISE_CORE}/src/Status.cpp
  ${NOISE_CORE}/src/Transport.cpp ${NOISE_CORE}/src/TransportFrameCodec.cpp)
sdk_add_include_directories(. port ${NOISE_CORE}/include)
if(NOT CHIP STREQUAL "bl618dg" AND NOT CHIP STREQUAL "bl616cl")
  message(FATAL_ERROR "Muse port supports bl618dg and bl616cl")
endif()
if(CHIP STREQUAL "bl616cl" AND "$ENV{COEX_DUAL_ANT_VALIDATION}" STREQUAL "ON")
  message(FATAL_ERROR "BL616CL uses the SDK combo RF path; disable COEX_DUAL_ANT_VALIDATION")
endif()
if(CONFIG_MUSE_MEDIA)
  if(CHIP STREQUAL "bl616cl")
    sdk_add_compile_definitions(-DMUSE_SCREEN_WIDTH=320 -DMUSE_SCREEN_HEIGHT=480)
  endif()
  add_subdirectory(components/muse)
endif()
if(CONFIG_MUSE_HOME_LINK)
  include(cmake/home_link.cmake)
endif()
# Device identity for link.register (protocols/DEVICE.md): one model id per
# board for every profile, under this port's own "bouffalo-" prefix.
if(BOARD STREQUAL "bl616cl_ave_v10")
  set(MUSE_MODEL_NAME "Bouffalo Lab BL616CL AVE V10")
elseif(BOARD STREQUAL "bl616cldk")
  set(MUSE_MODEL_NAME "Bouffalo Lab BL616CL-DK")
elseif(BOARD STREQUAL "bl618dgdk")
  set(MUSE_MODEL_NAME "Bouffalo Lab BL618DG-DK")
else()
  message(FATAL_ERROR "Add a model name for board ${BOARD}")
endif()
string(REPLACE "_" "-" MUSE_MODEL_ID "bouffalo-${BOARD}")
if(NOT MUSE_MODEL_ID MATCHES "^[a-z0-9-]+$")
  message(FATAL_ERROR "model_id ${MUSE_MODEL_ID} must match [a-z0-9-]{1,64}")
endif()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/muse_model.h"
  "#pragma once\n#define MUSE_MODEL_ID \"${MUSE_MODEL_ID}\"\n"
  "#define MUSE_MODEL_NAME \"${MUSE_MODEL_NAME}\"\n")
sdk_add_include_directories("${CMAKE_CURRENT_BINARY_DIR}/generated")
get_target_property(MUSE_SOURCES app SOURCES)
foreach(MUSE_SOURCE ${MUSE_SOURCES})
  if(MUSE_SOURCE MATCHES "\\.cpp$")
    set_source_files_properties(${MUSE_SOURCE} PROPERTIES COMPILE_OPTIONS "-std=c++17")
  endif()
endforeach()
sdk_add_compile_definitions(-DSHELL_CMD_SIZE=1024 -DCONFIG_MBEDTLS_USER_CONFIG_FILE=\"muse_tls_config.h\")
# Derive the application scan policy from the SDK board topology.
if(CONFIG_COEX_BOARD_TOPOLOGY_STANDALONE_DUAL_ANT)
  sdk_add_compile_definitions(-DCONFIG_MUSE_STANDALONE_DUAL_ANT=1)
endif()
execute_process(COMMAND git rev-parse --short=12 HEAD
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
  OUTPUT_VARIABLE MUSE_PORT_BUILD_SHA OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT MUSE_PORT_BUILD_SHA)
  set(MUSE_PORT_BUILD_SHA "unknown")
endif()
sdk_add_compile_definitions(-DMUSE_PORT_BUILD_SHA="${MUSE_PORT_BUILD_SHA}")
sdk_set_main_file(main.c)
project(muse_gadget)
