idf_component_register(SRCS "board_check.c" PRIV_REQUIRES robotcam_audio esp_psram esp_driver_jpeg
                       esp_driver_gpio esp_driver_uart esp_eth esp_event esp_netif esp_http_server
                       esp_timer esp_hw_support)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror=return-type)
target_link_options(${COMPONENT_LIB} INTERFACE
                    "LINKER:--wrap=_heap_start"
                    "LINKER:-T,${CMAKE_CURRENT_LIST_DIR}/ram_heap.ld")
set_property(TARGET ${COMPONENT_LIB} APPEND PROPERTY INTERFACE_LINK_DEPENDS
             "${CMAKE_CURRENT_LIST_DIR}/ram_heap.ld")
