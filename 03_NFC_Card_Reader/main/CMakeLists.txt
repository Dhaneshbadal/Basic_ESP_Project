
idf_component_register(
    SRCS
        "main.c"
        "wifi_portal.c"
        "pn532_reader.c"
        "storage.c"
        "time_sync.c"
        "serial_commands.c"
        "http_client.c"

    INCLUDE_DIRS
        "."

    REQUIRES
        nvs_flash
        esp_wifi
        esp_event
        esp_netif
        esp_http_server
        lwip
        jef-sure__pn532
        joltwallet__littlefs
        console
		json
        esp_http_client
        mbedtls
        esp-tls
)	
