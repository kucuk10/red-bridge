idf_component_register(
    SRCS app_main.cpp
         device_registry.cpp
         device_store.cpp
         homekit_bridge.cpp
         ir_executor.cpp
         setup_info.cpp
         web_api.cpp
         wifi.cpp
    INCLUDE_DIRS .
    EMBED_TXTFILES web/index.html
    REQUIRES redbridge_core ir
    PRIV_REQUIRES esp_http_server esp_wifi esp_netif esp_event esp_timer esp_app_format nvs_flash vfs)

target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Wshadow -Wno-missing-field-initializers -Wno-nonnull-compare)
