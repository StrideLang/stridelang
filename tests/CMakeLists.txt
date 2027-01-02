cmake_minimum_required(VERSION 3.13)
project(stridelang_tests LANGUAGES C CXX)

if (NOT TARGET gtest)
    include(FetchContent)
    FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG        release-1.12.0
    )
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
endif()

# Unit tests executable (runs in-process, deterministic, fast)
add_executable(stridelang_tests
    main.cpp
    stridec_test.cpp
    cli_test.cpp
    command_flasher_test.cpp
    device_probe_test.cpp
    cross_compile_test.cpp
    stm32_i2c_board_test.cpp
)

target_link_libraries(stridelang_tests PRIVATE
    stridec_driver
    StrideJit
    StrideParser
    StrideUtils
    StrideCodegen
    gtest

)

# strideroot's STM32 I2C drivers, run on this computer. A copy of stridelang
# inside another repo has no strideroot to take them from.
if (STRIDEROOT AND EXISTS "${STRIDEROOT}/drivers/i2c/stm32_i2c_common.h")
    target_sources(stridelang_tests PRIVATE stm32_i2c_driver_test.cpp)
    set_source_files_properties(stm32_i2c_driver_test.cpp PROPERTIES
        INCLUDE_DIRECTORIES "${STRIDEROOT}/drivers/i2c")
endif()

target_compile_definitions(stridelang_tests PRIVATE
    "-DSTRIDELANG_TESTS_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/data/\""
)

add_test(NAME stridelang_tests COMMAND stridelang_tests)

# End-to-end CMake integration test using CMake's built-in build-and-test runner
add_test(
    NAME StrideCMakeIntegrationTest
    COMMAND ${CMAKE_CTEST_COMMAND}
        --build-and-test "${CMAKE_CURRENT_SOURCE_DIR}/data/cmake_test_project"
                         "${CMAKE_CURRENT_BINARY_DIR}/cmake_test_project_build"
        --build-generator "${CMAKE_GENERATOR}"
        --build-config "$<CONFIG>"
        --build-options "-DSTRIDE_CMAKE_MODULE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../cmake"
                        "-DSTRIDE_COMPILER_BIN=$<TARGET_FILE:stridec>"
                        "-DSTRIDE_COMPILER_ARGS=--strideroot=${STRIDEROOT}"
        --test-command test_dsp_firmware
)

if(STRIDEROOT AND EXISTS "${STRIDEROOT}")
    list(APPEND STRIDE_COMPILER_ARGS "--strideroot=${STRIDEROOT}")
endif()
set(STRIDE_CMAKE_MODULE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../cmake")
add_subdirectory("data/cmake_test_project/")
