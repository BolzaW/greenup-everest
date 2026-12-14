# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.16)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(greenup_everest_tests LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    enable_testing()
endif()

if(NOT TARGET greenup_driver)
    add_subdirectory(
        "${CMAKE_CURRENT_SOURCE_DIR}/../modules/GreenupPremiumBSP/driver"
        "${CMAKE_CURRENT_BINARY_DIR}/greenup_driver"
    )
endif()

if(NOT TARGET greenup_rfid)
    add_subdirectory(
        "${CMAKE_CURRENT_SOURCE_DIR}/../modules/GreenupRfidReader/reader"
        "${CMAKE_CURRENT_BINARY_DIR}/greenup_rfid"
    )
endif()

if(NOT TARGET greenup_fm6_sim)
    add_subdirectory(
        "${CMAKE_CURRENT_SOURCE_DIR}/../tools/greenup-fm6-sim"
        "${CMAKE_CURRENT_BINARY_DIR}/greenup_fm6_sim"
    )
endif()

find_package(GTest QUIET)
if(NOT GTest_FOUND)
    include(FetchContent)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        googletest
        URL https://github.com/google/googletest/releases/download/v1.15.2/googletest-1.15.2.tar.gz
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(googletest)
endif()

add_executable(greenup_driver_tests
    AtmegaFm6Simulator.cpp
    test_protocol.cpp
    test_transport_pty.cpp
    test_handshake_fm6.cpp
    test_state_mapper.cpp
    test_energy_integrator.cpp
    test_rfid_reader.cpp
    test_kitcom_regression_matrix.cpp
    test_fm6_simulator.cpp
)

target_compile_features(greenup_driver_tests PRIVATE cxx_std_17)

target_compile_options(greenup_driver_tests
    PRIVATE
        -Wall
        -Wextra
        -Wpedantic
)

target_link_libraries(greenup_driver_tests
    PRIVATE
        greenup_driver
        greenup_rfid
        greenup_fm6_sim
        GTest::gtest_main
        util
)

include(GoogleTest)
gtest_discover_tests(greenup_driver_tests)

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_FOUND)
    add_test(
        NAME OcppBenchTest
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_ocpp_bench.py"
    )
endif()
