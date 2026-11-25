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
    REQUIRES redbridge_core ir
    PRIV_REQUIRES esp_http_server esp_wifi esp_netif esp_event esp_timer esp_app_format nvs_flash vfs)

target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Wshadow -Wno-missing-field-initializers -Wno-nonnull-compare)

# The setup UI is a single HTML file, gzipped at build time and served as-is
# (Content-Encoding: gzip), so the browser does the decompression.
idf_build_get_property(python PYTHON)
set(web_src ${CMAKE_CURRENT_SOURCE_DIR}/web/index.html)
set(web_gz ${CMAKE_CURRENT_BINARY_DIR}/index.html.gz)
add_custom_command(
    OUTPUT ${web_gz}
    COMMAND ${python} ${CMAKE_SOURCE_DIR}/tools/gzip_asset.py ${web_src} ${web_gz}
    DEPENDS ${web_src} ${CMAKE_SOURCE_DIR}/tools/gzip_asset.py
    COMMENT "Compressing web UI"
    VERBATIM)
add_custom_target(redbridge_web_ui DEPENDS ${web_gz})
add_dependencies(${COMPONENT_LIB} redbridge_web_ui)
target_add_binary_data(${COMPONENT_LIB} ${web_gz} BINARY)
