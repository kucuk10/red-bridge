idf_component_register(SRCS src/ir_transmitter.cpp
                            src/ir_receiver.cpp
                            src/ir_learner.cpp
                       INCLUDE_DIRS include
                       REQUIRES redbridge_core esp_driver_rmt esp_driver_gpio freertos
                       PRIV_REQUIRES esp_timer log)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Wshadow -Wno-missing-field-initializers -Wno-nonnull-compare)
