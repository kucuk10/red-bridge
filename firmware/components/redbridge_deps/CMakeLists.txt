# No sources: this component only exists to pull the C libraries in idf_component.yml
# into the ESP-IDF build that esp-idf-sys drives, so the Rust code can link against them.
idf_component_register(REQUIRES esp_hap_core esp_hap_apple_profiles esp_hap_platform)
