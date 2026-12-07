# SPDX-License-Identifier: Apache-2.0

find_package(Threads REQUIRED)

add_library(greenup_driver STATIC
    GreenupProtocol.cpp
    GreenupSerialTransport.cpp
    GreenupStateMapper.cpp
    GreenupEnergyIntegrator.cpp
    GreenupController.cpp
)

target_include_directories(greenup_driver
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_compile_features(greenup_driver PUBLIC cxx_std_17)

target_compile_options(greenup_driver
    PRIVATE
        -Wall
        -Wextra
        -Wpedantic
)

target_link_libraries(greenup_driver
    PUBLIC
        Threads::Threads
)
