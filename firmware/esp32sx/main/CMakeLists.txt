include("${CMAKE_CURRENT_LIST_DIR}/../../common/common.cmake")
idf_component_register(SRCS "main.cpp" "hold_button.cpp" "status_led.cpp" "status_panel.cpp" "swd_fast.cpp"
                       "../../common/net/network_console.cpp"
                       "../../common/net/usb_data_stream.cpp"
                       "../../common/net/wireless_uart_bridge.cpp" ${XRDAP_COMMON_SRCS}
                       "lvgl_port.cpp"
                       "st7789_display.cpp"
                       "touch_cst816d.cpp"
                       "touch_test_ui.cpp"
                       "ui_dashboard.cpp"
                       EMBED_FILES "resources/boot_animation.gif"
                       INCLUDE_DIRS "." ${XRDAP_COMMON_INCLUDES}
                       REQUIRES ${XRDAP_COMMON_REQUIRES} esp_lcd esp_driver_spi
                                esp_driver_i2c lvgl esp_adc
                       LDFRAGMENTS "../../common/linker.lf")
