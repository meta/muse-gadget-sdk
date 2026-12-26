# Keep the upstream checkout untouched and reuse its discovery implementation.
set(MUSE_DISCOVERY_SOURCE "${MUSE_SDK_ROOT}/esp32/main/net_discovery.c")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${MUSE_DISCOVERY_SOURCE}")
file(READ "${MUSE_DISCOVERY_SOURCE}" discovery)
foreach(header esp_heap_caps.h esp_log.h esp_netif.h esp_netif_net_stack.h esp_timer.h freertos/FreeRTOS.h freertos/task.h wifi_mgr.h)
  string(REPLACE "#include \"${header}\"" "" discovery "${discovery}")
endforeach()
string(REPLACE "#include \"net_discovery.h\"" "#include \"muse_discovery_adapter.h\"" discovery "${discovery}")
# The current port's control receiver/writer has an 8188-byte message limit.
# Preserve the upstream budget/truncation reports instead of silently truncating JSON.
set(budget "#define DISCOVERY_MAX_JSON_BYTES (256 * 1024)")
string(FIND "${discovery}" "${budget}" budget_offset)
if(budget_offset EQUAL -1)
  message(FATAL_ERROR "Upstream discovery budget changed: review the Home Link adapter")
endif()
string(REPLACE "${budget}" "#define DISCOVERY_MAX_JSON_BYTES 7000" discovery "${discovery}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/muse_net_discovery.c" "${discovery}")
target_sources(app PRIVATE port/muse_home_link.c port/muse_tunnel_wire.c
  port/muse_discovery.c "${CMAKE_CURRENT_BINARY_DIR}/generated/muse_net_discovery.c")
