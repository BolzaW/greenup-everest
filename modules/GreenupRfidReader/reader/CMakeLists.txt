# SPDX-License-Identifier: Apache-2.0

find_package(Threads REQUIRED)
find_package(PkgConfig QUIET)

set(GREENUP_HAS_LIBGPIOD FALSE)
if(PkgConfig_FOUND)
    pkg_check_modules(LIBGPIOD QUIET libgpiod)
    if(LIBGPIOD_FOUND)
        set(GREENUP_HAS_LIBGPIOD TRUE)
    endif()
endif()

if(NOT GREENUP_HAS_LIBGPIOD)
    find_path(LIBGPIOD_INCLUDE_DIR gpiod.h)
    find_library(LIBGPIOD_LIBRARY gpiod)
    if(LIBGPIOD_INCLUDE_DIR AND LIBGPIOD_LIBRARY)
        set(GREENUP_HAS_LIBGPIOD TRUE)
        set(LIBGPIOD_INCLUDE_DIRS "${LIBGPIOD_INCLUDE_DIR}")
        set(LIBGPIOD_LIBRARIES "${LIBGPIOD_LIBRARY}")
    endif()
endif()

add_library(greenup_rfid STATIC
    RfidUidCodec.cpp
    UsbAcmRfidReader.cpp
    WiegandGpioReader.cpp
)

target_include_directories(greenup_rfid
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_compile_features(greenup_rfid PUBLIC cxx_std_17)

target_compile_options(greenup_rfid
    PRIVATE
        -Wall
        -Wextra
        -Wpedantic
)

target_link_libraries(greenup_rfid
    PUBLIC
        Threads::Threads
)

if(GREENUP_HAS_LIBGPIOD)
    include(CheckSymbolExists)
    set(CMAKE_REQUIRED_INCLUDES ${LIBGPIOD_INCLUDE_DIRS})
    set(CMAKE_REQUIRED_LIBRARIES ${LIBGPIOD_LIBRARIES})
    check_symbol_exists(gpiod_chip_open_by_name "gpiod.h" GREENUP_HAVE_LIBGPIOD_V1)
    unset(CMAKE_REQUIRED_INCLUDES)
    unset(CMAKE_REQUIRED_LIBRARIES)

    target_compile_definitions(greenup_rfid PUBLIC GREENUP_HAVE_LIBGPIOD=1)
    if(NOT GREENUP_HAVE_LIBGPIOD_V1)
        target_compile_definitions(greenup_rfid PUBLIC GREENUP_LIBGPIOD_V2=1)
    endif()
    target_include_directories(greenup_rfid PRIVATE ${LIBGPIOD_INCLUDE_DIRS})
    target_link_libraries(greenup_rfid PUBLIC ${LIBGPIOD_LIBRARIES})
endif()
