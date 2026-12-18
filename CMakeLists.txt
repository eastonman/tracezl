cmake_minimum_required(VERSION 3.20.2)

project(tracezl VERSION 0.2.0 LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(TRACEZL_ENABLE_TRAINING "Enable OpenZL compressor training support" ON)
option(TRACEZL_BUILD_TESTS "Build unit and integration tests" ON)
option(TRACEZL_BUILD_BENCHMARKS "Build internal ablation benchmark binaries" OFF)
option(TRACEZL_BUILD_FUZZERS "Build libFuzzer targets (requires Clang)" OFF)
option(TRACEZL_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(TRACEZL_ALLOW_FETCHCONTENT "Allow FetchContent fallback when dependencies are not preinstalled" ON)

find_package(Threads REQUIRED)

if(TRACEZL_ALLOW_FETCHCONTENT)
    find_package(OpenZL CONFIG QUIET)
else()
    find_package(OpenZL CONFIG REQUIRED)
endif()

if(TARGET OpenZL::openzl_cpp AND TARGET OpenZL::openzl)
    set(TRACEZL_OPENZL_CPP_TARGET OpenZL::openzl_cpp)
    set(TRACEZL_OPENZL_TARGET OpenZL::openzl)
    set(TRACEZL_OPENZL_FROM_PACKAGE TRUE)
else()
    include(FetchContent)
    set(OPENZL_INSTALL OFF CACHE BOOL "" FORCE)
    set(OPENZL_BUILD_CLI OFF CACHE BOOL "" FORCE)
    set(OPENZL_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(OPENZL_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
    set(OPENZL_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(OPENZL_BUILD_CUSTOM_PARSERS OFF CACHE BOOL "" FORCE)
    set(OPENZL_BUILD_PYTHON_EXT OFF CACHE BOOL "" FORCE)
    if(TRACEZL_ENABLE_TRAINING)
        set(OPENZL_BUILD_TOOLS ON CACHE BOOL "" FORCE)
        set(OPENZL_BUILD_LOGGER ON CACHE BOOL "" FORCE)
    else()
        set(OPENZL_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
        set(OPENZL_BUILD_LOGGER OFF CACHE BOOL "" FORCE)
    endif()

    FetchContent_Declare(
        openzl
        GIT_REPOSITORY https://github.com/facebook/openzl.git
        GIT_TAG 32246b48faee46807f84183dac4db479089f5445
        GIT_SHALLOW FALSE
        PATCH_COMMAND ${CMAKE_COMMAND} -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/patch_openzl.cmake"
    )
    FetchContent_MakeAvailable(openzl)

    set(TRACEZL_OPENZL_CPP_TARGET openzl_cpp)
    set(TRACEZL_OPENZL_TARGET openzl)
    set(TRACEZL_OPENZL_FROM_PACKAGE FALSE)
endif()

if(TRACEZL_ALLOW_FETCHCONTENT)
    find_package(CLI11 QUIET)
else()
    find_package(CLI11 REQUIRED)
endif()

if(NOT TARGET CLI11::CLI11)
    include(FetchContent)
    FetchContent_Declare(
        cli11
        GIT_REPOSITORY https://github.com/CLIUtils/CLI11.git
        GIT_TAG v2.4.2
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(cli11)
endif()

if(NOT TARGET CLI11::CLI11)
    message(FATAL_ERROR "CLI11::CLI11 target is not available")
endif()

function(tracezl_mark_system_includes target)
    if(TARGET ${target})
        get_target_property(_includes ${target} INTERFACE_INCLUDE_DIRECTORIES)
        if(_includes)
            set_target_properties(${target} PROPERTIES
                INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${_includes}"
            )
        endif()
    endif()
endfunction()

if(NOT TRACEZL_OPENZL_FROM_PACKAGE)
    foreach(_t IN ITEMS openzl openzl_deps openzl_cpp tools_training tools_io logger)
        tracezl_mark_system_includes(${_t})
    endforeach()
endif()

if(TRACEZL_ENABLE_TRAINING)
    if(TRACEZL_OPENZL_FROM_PACKAGE)
        get_filename_component(_openzl_cmake_dir "${OpenZL_DIR}" ABSOLUTE)
        get_filename_component(_openzl_prefix "${_openzl_cmake_dir}/../../.." ABSOLUTE)

        find_library(TRACEZL_OPENZL_TOOLS_TRAINING_LIB
            NAMES tools_training
            PATHS "${_openzl_prefix}/lib" "${_openzl_prefix}/lib64"
            NO_DEFAULT_PATH
        )
        find_library(TRACEZL_OPENZL_TOOLS_IO_LIB
            NAMES tools_io
            PATHS "${_openzl_prefix}/lib" "${_openzl_prefix}/lib64"
            NO_DEFAULT_PATH
        )
        find_library(TRACEZL_OPENZL_LOGGER_LIB
            NAMES logger
            PATHS "${_openzl_prefix}/lib" "${_openzl_prefix}/lib64"
            NO_DEFAULT_PATH
        )
        find_path(TRACEZL_OPENZL_TOOLS_INCLUDE_DIR
            NAMES tools/training/train.h
            PATHS "${_openzl_prefix}/include"
            NO_DEFAULT_PATH
        )

        if(NOT TRACEZL_OPENZL_TOOLS_TRAINING_LIB OR NOT TRACEZL_OPENZL_TOOLS_IO_LIB OR NOT TRACEZL_OPENZL_LOGGER_LIB OR NOT TRACEZL_OPENZL_TOOLS_INCLUDE_DIR)
            message(FATAL_ERROR "OpenZL training libraries/headers not found under ${_openzl_prefix}")
        endif()

        if(NOT TARGET OpenZL::logger)
            add_library(OpenZL::logger STATIC IMPORTED)
            set_target_properties(OpenZL::logger PROPERTIES
                IMPORTED_LOCATION "${TRACEZL_OPENZL_LOGGER_LIB}"
                INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${TRACEZL_OPENZL_TOOLS_INCLUDE_DIR}"
            )
        endif()
        if(NOT TARGET OpenZL::tools_io)
            add_library(OpenZL::tools_io STATIC IMPORTED)
            set_target_properties(OpenZL::tools_io PROPERTIES
                IMPORTED_LOCATION "${TRACEZL_OPENZL_TOOLS_IO_LIB}"
                INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${TRACEZL_OPENZL_TOOLS_INCLUDE_DIR}"
                INTERFACE_LINK_LIBRARIES "OpenZL::openzl_cpp;OpenZL::logger"
            )
        endif()
        if(NOT TARGET OpenZL::tools_training)
            add_library(OpenZL::tools_training STATIC IMPORTED)
            set_target_properties(OpenZL::tools_training PROPERTIES
                IMPORTED_LOCATION "${TRACEZL_OPENZL_TOOLS_TRAINING_LIB}"
                INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${TRACEZL_OPENZL_TOOLS_INCLUDE_DIR}"
                INTERFACE_LINK_LIBRARIES "OpenZL::tools_io;OpenZL::logger;OpenZL::openzl_cpp;OpenZL::openzl"
            )
        endif()
        set(TRACEZL_TOOLS_TRAINING_TARGET OpenZL::tools_training)
    else()
        set(TRACEZL_TOOLS_TRAINING_TARGET tools_training)
    endif()
endif()

function(tracezl_apply_warnings target)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
        if(TRACEZL_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()

add_library(tracezl_core STATIC
    src/common.cpp
    src/container.cpp
    src/frame_reader.cpp
    src/gshare_predictor.cpp
    src/gshare_codec.cpp
    src/config_wrapper.cpp
    src/compress.cpp
    src/decompress.cpp
)

target_include_directories(tracezl_core
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_definitions(tracezl_core PUBLIC
    TRACEZL_VERSION="${PROJECT_VERSION}"
    TRACEZL_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
    TRACEZL_COMPILER_ID="${CMAKE_CXX_COMPILER_ID}"
)

target_link_libraries(tracezl_core
    PUBLIC
        ${TRACEZL_OPENZL_CPP_TARGET}
        ${TRACEZL_OPENZL_TARGET}
        Threads::Threads
)

tracezl_apply_warnings(tracezl_core)

if(TRACEZL_ENABLE_TRAINING)
    add_library(tracezl_training STATIC
        src/train.cpp
    )
    target_link_libraries(tracezl_training
        PUBLIC
            tracezl_core
        PRIVATE
            ${TRACEZL_TOOLS_TRAINING_TARGET}
    )
    tracezl_apply_warnings(tracezl_training)
endif()

add_executable(tracezl
    src/main.cpp
)

if(TRACEZL_ENABLE_TRAINING)
    target_link_libraries(tracezl PRIVATE
        tracezl_training
        tracezl_core
        CLI11::CLI11
    )
    target_compile_definitions(tracezl PRIVATE TRACEZL_HAS_TRAINING=1)
else()
    target_link_libraries(tracezl PRIVATE
        tracezl_core
        CLI11::CLI11
    )
endif()

tracezl_apply_warnings(tracezl)

include(GNUInstallDirs)
install(TARGETS tracezl RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

if(TRACEZL_BUILD_TESTS)
    enable_testing()

    add_executable(test_container_and_pool test/test_container_and_pool.cpp)
    target_link_libraries(test_container_and_pool PRIVATE tracezl_core)
    tracezl_apply_warnings(test_container_and_pool)
    add_test(NAME container_and_pool COMMAND test_container_and_pool)

    add_executable(test_frame_reader test/test_frame_reader.cpp)
    target_link_libraries(test_frame_reader PRIVATE tracezl_core)
    tracezl_apply_warnings(test_frame_reader)
    add_test(NAME frame_reader COMMAND test_frame_reader)

    add_executable(test_gshare_predictor test/test_gshare_predictor.cpp)
    target_link_libraries(test_gshare_predictor PRIVATE tracezl_core)
    tracezl_apply_warnings(test_gshare_predictor)
    add_test(NAME gshare_predictor COMMAND test_gshare_predictor)

    add_executable(test_custom_codec_prototype test/test_custom_codec_prototype.cpp)
    target_link_libraries(test_custom_codec_prototype PRIVATE tracezl_core)
    tracezl_apply_warnings(test_custom_codec_prototype)
    add_test(NAME custom_codec_prototype COMMAND test_custom_codec_prototype)

    add_executable(fuzz_decompress_standalone test/fuzz_decompress.cpp)
    target_compile_definitions(fuzz_decompress_standalone PRIVATE TRACEZL_FUZZ_STANDALONE=1)
    target_link_libraries(fuzz_decompress_standalone PRIVATE tracezl_core)
    tracezl_apply_warnings(fuzz_decompress_standalone)
    add_test(NAME fuzz_decompress_standalone COMMAND fuzz_decompress_standalone)

    if(TRACEZL_ENABLE_TRAINING)
        add_executable(test_gshare_integration test/test_gshare_integration.cpp)
        target_link_libraries(test_gshare_integration PRIVATE tracezl_training tracezl_core)
        tracezl_apply_warnings(test_gshare_integration)
        add_test(NAME gshare_integration COMMAND test_gshare_integration)
    endif()
endif()

if(TRACEZL_BUILD_BENCHMARKS)
    add_executable(ablation_bench bench/ablation_bench.cpp)
    target_include_directories(ablation_bench PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/bench")
    target_link_libraries(ablation_bench PRIVATE tracezl_core)
    tracezl_apply_warnings(ablation_bench)
endif()

if(TRACEZL_BUILD_FUZZERS)
    add_executable(fuzz_decompress test/fuzz_decompress.cpp)
    target_compile_options(fuzz_decompress PRIVATE -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all)
    target_link_options(fuzz_decompress PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_libraries(fuzz_decompress PRIVATE tracezl_core)
    tracezl_apply_warnings(fuzz_decompress)
endif()
