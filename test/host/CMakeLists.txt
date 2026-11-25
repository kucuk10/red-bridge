# Host unit tests for components/redbridge_core.
#   cmake -S test/host -B build-host && cmake --build build-host && ctest --test-dir build-host
cmake_minimum_required(VERSION 3.24)
project(redbridge_host_tests LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(FetchContent)
FetchContent_Declare(cjson
    URL https://github.com/DaveGamble/cJSON/archive/refs/tags/v1.7.19.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP ON)
FetchContent_Declare(doctest
    URL https://github.com/doctest/doctest/archive/refs/tags/v2.4.12.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP ON)
FetchContent_GetProperties(cjson)
if(NOT cjson_POPULATED)
    FetchContent_Populate(cjson)
endif()
FetchContent_GetProperties(doctest)
if(NOT doctest_POPULATED)
    FetchContent_Populate(doctest)
endif()

add_library(cjson STATIC ${cjson_SOURCE_DIR}/cJSON.c)
target_include_directories(cjson PUBLIC ${cjson_SOURCE_DIR})

add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../components/redbridge_core redbridge_core)
target_compile_options(redbridge_core PRIVATE -Wall -Wextra -Wshadow -Wconversion -Wno-sign-conversion -Werror)
if(NOT MSVC)
    target_compile_options(redbridge_core PRIVATE -fsanitize=address,undefined)
    target_link_options(redbridge_core PUBLIC -fsanitize=address,undefined)
endif()

add_executable(core_tests
    main.cpp
    ir_signal_test.cpp
    device_test.cpp
    planner_test.cpp
    json_test.cpp)
target_include_directories(core_tests PRIVATE ${doctest_SOURCE_DIR})
target_link_libraries(core_tests PRIVATE redbridge_core)
target_compile_options(core_tests PRIVATE -Wall -Wextra -fsanitize=address,undefined)

enable_testing()
add_test(NAME core_tests COMMAND core_tests)
