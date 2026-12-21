include("${CMAKE_CURRENT_LIST_DIR}/../../common/common.cmake")
idf_component_register(SRCS "main.cpp" "hold_button.cpp" "status_led.cpp" "status_panel.cpp" "swd_fast.cpp"
                       "../../common/net/network_console.cpp"
                       "../../common/net/usb_data_stream.cpp"
                       "../../common/net/wireless_uart_bridge.cpp" ${XRDAP_COMMON_SRCS}
                       "lvgl_port.cpp"
                       "st7789_display.cpp"
                       "touch_cst816d.cpp"
                       "ui_dashboard.cpp"
                       "ui_assets/hz_dap_assets.cpp"
                       "ui_assets/hz_font_cjk_17.c"
                       "ui_assets/hz_font_cjk_20.c"
                       "ui_assets/hz_font_inter_15.c"
                       "ui_assets/hz_font_inter_17.c"
                       "ui_assets/hz_font_inter_20.c"
                       "ui_assets/hz_font_sg_17.c"
                       "ui_assets/hz_font_sg_18.c"
                       "ui_assets/hz_font_sg_20.c"
                       "ui_assets/hz_font_sg_24.c"
                       "ui_assets/hz_font_sg_28.c"
                       "ui_assets/hz_font_sg_30.c"
                       "ui_assets/hz_font_sg_32.c"
                       "ui_assets/hz_font_sg_38.c"
                       "ui_assets/hz_font_sg_42.c"
                       "ui_assets/hz_font_sg_66.c"
                       EMBED_FILES "resources/boot_animation.gif"
                       INCLUDE_DIRS "." ${XRDAP_COMMON_INCLUDES}
                       REQUIRES ${XRDAP_COMMON_REQUIRES} esp_lcd esp_driver_spi
                                esp_driver_i2c lvgl esp_adc
                       LDFRAGMENTS "../../common/linker.lf")

target_compile_definitions(${COMPONENT_LIB} PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)
