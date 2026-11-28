set(gui_sources "djlink_gui_model.c" "djlink_ui_model.c" "djlink_ui_jobs.c" "djlink_ui_snapshot.c" "djlink_ui_media.c")
set(gui_requires esp_driver_gpio esp_driver_spi esp_driver_i2c esp_lcd efuse esp_timer heap
    espressif__esp_lcd_co5300 espressif__esp_lcd_touch_cst9220 lvgl__lvgl djlink_audio_output djlink_storage djlink_settings)
if(DJLINK_BOARD STREQUAL "mosaico")
    option(DJLINK_GUI_COST_SAMPLING "Enable sampled GUI cost profiling" OFF)
    list(APPEND gui_sources "djlink_gui.c" "djlink_gui_mock.c" "djlink_gui_loader.c"
        "djlink_gui_runtime.c" "djlink_gui_scene.c" "djlink_gui_jog.c" "djlink_draw_profile.c" "fonts/djlink_font_jp_20.c")
    if(DJLINK_GUI_COST_SAMPLING)
        list(APPEND gui_sources "djlink_gui_cost.c" "djlink_gui_cost_wrap.c")
    endif()
    set(gui_ldfragments "gui_hotpath.lf")
else()
    list(APPEND gui_sources "djlink_gui_stub.c")
endif()
idf_component_register(SRCS ${gui_sources} INCLUDE_DIRS "include" REQUIRES ${gui_requires}
    LDFRAGMENTS ${gui_ldfragments})
if(DJLINK_BOARD STREQUAL "mosaico")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE DJLINK_GUI_COST_SAMPLING=$<BOOL:${DJLINK_GUI_COST_SAMPLING}>)
    idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
    target_include_directories(${lvgl_lib} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/include")
endif()

if(DJLINK_BOARD STREQUAL "mosaico" AND DJLINK_GUI_COST_SAMPLING)
    foreach(cost_symbol lv_draw_sw_image lv_draw_sw_fill lv_draw_sw_label lv_draw_sw_arc
        lv_draw_sw_border lv_draw_sw_box_shadow lv_draw_line_iterate lv_draw_dispatch
        lv_obj_send_event lv_malloc lv_malloc_zeroed lv_realloc lv_free)
        target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${cost_symbol}" "-Wl,-u,__wrap_${cost_symbol}")
    endforeach()
endif()

if(DJLINK_BOARD STREQUAL "mosaico")
    set_source_files_properties(djlink_gui_runtime.c PROPERTIES
        COMPILE_OPTIONS "-fstack-usage;-Wframe-larger-than=3072;-Werror=frame-larger-than=3072")
endif()
