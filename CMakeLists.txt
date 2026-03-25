cmake_minimum_required(VERSION 3.20)
project(tracezl CXX)

set(CMAKE_CXX_STANDARD 17)

find_package(OpenZL REQUIRED)

# If OpenZL was found, these should be available.
# However, our custom OpenZL package manually installed tools libraries.
# We need to find them.

find_path(OPENZL_TOOLS_INCLUDE_DIR tools/io/InputSetBuilder.h)
include_directories(${OPENZL_TOOLS_INCLUDE_DIR})

# Find static libraries for tools
find_library(LIB_TOOLS_TRAINING tools_training REQUIRED)
find_library(LIB_TOOLS_IO tools_io REQUIRED)
find_library(LIB_LOGGER logger REQUIRED)

find_package(CLI11 REQUIRED)

add_executable(tracezl
    src/main.cpp
    src/common.cpp
    src/frame_reader.cpp
    src/gshare_predictor.cpp
    src/gshare_codec.cpp
    src/config_wrapper.cpp
    src/train.cpp
    src/compress.cpp
    src/decompress.cpp
)

# Link against OpenZL core and tools
target_link_libraries(tracezl PRIVATE
    ${LIB_TOOLS_TRAINING}
    ${LIB_TOOLS_IO}
    ${LIB_LOGGER}
    OpenZL::openzl_cpp
    OpenZL::openzl
    CLI11::CLI11
)

target_include_directories(tracezl PRIVATE
    src
    "${CMAKE_CURRENT_SOURCE_DIR}/openzl-src/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/openzl-src"
)

install(TARGETS tracezl DESTINATION bin)

# Shared library for unit tests (all sources except main)
add_library(tracezl_lib STATIC
    src/common.cpp
    src/frame_reader.cpp
    src/gshare_predictor.cpp
    src/gshare_codec.cpp
    src/config_wrapper.cpp
    src/train.cpp
    src/compress.cpp
    src/decompress.cpp
)
target_include_directories(tracezl_lib PUBLIC
    src
    "${CMAKE_CURRENT_SOURCE_DIR}/openzl-src/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/openzl-src"
)
target_link_libraries(tracezl_lib PUBLIC
    ${LIB_TOOLS_TRAINING}
    ${LIB_TOOLS_IO}
    ${LIB_LOGGER}
    OpenZL::openzl_cpp
    OpenZL::openzl
)

# Test: frame reader unit test
enable_testing()
add_executable(test_frame_reader test/test_frame_reader.cpp)
target_link_libraries(test_frame_reader PRIVATE tracezl_lib)
add_test(NAME frame_reader COMMAND test_frame_reader)

# Test: gshare predictor unit test
add_executable(test_gshare_predictor test/test_gshare_predictor.cpp)
target_link_libraries(test_gshare_predictor PRIVATE tracezl_lib)
add_test(NAME gshare_predictor COMMAND test_gshare_predictor)

# Test: custom codec prototype (feasibility gate)
add_executable(test_custom_codec_prototype test/test_custom_codec_prototype.cpp)
target_link_libraries(test_custom_codec_prototype PRIVATE tracezl_lib)
add_test(NAME custom_codec_prototype COMMAND test_custom_codec_prototype)

# Test: gshare integration tests
add_executable(test_gshare_integration test/test_gshare_integration.cpp)
target_link_libraries(test_gshare_integration PRIVATE tracezl_lib)
add_test(NAME gshare_integration COMMAND test_gshare_integration)
