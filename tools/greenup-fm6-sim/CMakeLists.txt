# SPDX-License-Identifier: Apache-2.0

find_package(Threads REQUIRED)

add_library(greenup_fm6_sim STATIC
    Fm6BoardEngine.cpp
    PtyDevice.cpp
    RfidUsbEmulator.cpp
    BoardWorker.cpp
    SimControlServer.cpp
)

target_include_directories(greenup_fm6_sim
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_link_libraries(greenup_fm6_sim
    PUBLIC
        greenup_driver
        Threads::Threads
        util
)

target_compile_features(greenup_fm6_sim PUBLIC cxx_std_17)
target_compile_options(greenup_fm6_sim PRIVATE -Wall -Wextra -Wpedantic)

add_executable(greenup-fm6-sim
    main.cpp
)

target_link_libraries(greenup-fm6-sim
    PRIVATE
        greenup_fm6_sim
)

target_compile_features(greenup-fm6-sim PRIVATE cxx_std_17)
target_compile_options(greenup-fm6-sim PRIVATE -Wall -Wextra -Wpedantic)
