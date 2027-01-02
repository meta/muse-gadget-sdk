# Lua apps (CONFIG_MUSE_LUA_APPS); without it this builds nothing.
# Requirements resolve before Kconfig loads, so registration is unconditional
# and only the sources are conditional (as in components/muse_apps).
# Lua 5.4.7 is vendored under lua/ (MIT, see lua/LICENSE): the core plus the
# base/table/string/math/utf8/coroutine libraries. No io/os/package/debug:
# a script gets the gadget table and nothing else.
set(srcs)
if(CONFIG_MUSE_LUA_APPS)
    set(srcs
        muse_lua_apps.c
        lua/lapi.c lua/lcode.c lua/lctype.c lua/ldebug.c lua/ldo.c lua/ldump.c
        lua/lfunc.c lua/lgc.c lua/llex.c lua/lmem.c lua/lobject.c lua/lopcodes.c
        lua/lparser.c lua/lstate.c lua/lstring.c lua/ltable.c lua/ltm.c
        lua/lundump.c lua/lvm.c lua/lzio.c
        lua/lauxlib.c lua/lbaselib.c lua/lcorolib.c lua/lmathlib.c
        lua/lstrlib.c lua/ltablib.c lua/lutf8lib.c
    )
endif()
idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include" "lua"
    PRIV_REQUIRES muse capabilities_registry esp_timer esp_hw_support
)
if(CONFIG_MUSE_LUA_APPS)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE LUA_USE_C89)
    target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-error -Os)
endif()

if(CONFIG_MUSE_LUA_APPS AND CONFIG_LV_USE_LODEPNG)
    # The PNG decoder at -Os, as this component builds: ui_image_load
    # decodes once per picture, and the 2.16's OTA slot is the budget
    # that made Lua worth having beside the WebAssembly engine.
    idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
    idf_component_get_property(lvgl_dir lvgl__lvgl COMPONENT_DIR)
    set_source_files_properties(
        "${lvgl_dir}/src/libs/lodepng/lodepng.c"
        "${lvgl_dir}/src/image/lv_lodepng.c"
        TARGET_DIRECTORY ${lvgl_lib} PROPERTIES COMPILE_OPTIONS "-Os")
endif()
