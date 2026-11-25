# Platform-independent RedBridge logic: device model, IR codecs, action planner, JSON.
# Builds as an ESP-IDF component on target and as a plain library for host tests (test/host).

set(RB_CORE_SRCS
    src/accessory.cpp
    src/device.cpp
    src/ir_signal.cpp
    src/json.cpp
    src/planner.cpp)

if(ESP_PLATFORM)
    idf_component_register(SRCS ${RB_CORE_SRCS}
                           INCLUDE_DIRS include)
    target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Wshadow -Wconversion -Wno-sign-conversion
        # Designated initializers intentionally leave members defaulted; cJSON_ArrayForEach
        # null-checks its argument, which is a reference here.
        -Wno-missing-field-initializers -Wno-nonnull-compare)
else()
    add_library(redbridge_core STATIC ${RB_CORE_SRCS})
    target_include_directories(redbridge_core PUBLIC include)
    target_compile_features(redbridge_core PUBLIC cxx_std_23)
    target_link_libraries(redbridge_core PUBLIC cjson)
endif()
