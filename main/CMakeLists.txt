idf_component_register(SRCS "app_main.c" "camera.c" "frame_wire.c" "frame_store.c" "network.c" "webcam.c"
                            "calibration_led.c"
    INCLUDE_DIRS "."
    REQUIRES esp_video usb_device_uvc espressif__tinyusb esp_eth esp_netif esp_event esp_http_server
             nvs_flash esp_timer esp_driver_gpio esp_driver_i2c esp_driver_uart esp_hw_support esp_system
    PRIV_REQUIRES robotcam_audio)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror=return-type)
