# Compile upstream discovery with the Bouffalo platform adapter and control limit.
set(MUSE_DISCOVERY_SOURCE "${MUSE_ESP32_MAIN}/net_discovery.c")
set_source_files_properties("${MUSE_DISCOVERY_SOURCE}" PROPERTIES
  COMPILE_DEFINITIONS "MUSE_DISCOVERY_BOUFFALO=1;DISCOVERY_MAX_JSON_BYTES=7000")
target_sources(app PRIVATE port/muse_home_link.c port/muse_tunnel_wire.c
  port/muse_discovery.c "${MUSE_DISCOVERY_SOURCE}")
