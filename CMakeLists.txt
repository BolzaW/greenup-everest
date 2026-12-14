cmake_minimum_required(VERSION 3.16)

project(greenup-everest
    VERSION 0.1.0
    DESCRIPTION "Native EVerest driver for Legrand Green'up Premium EV chargers"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(BUILD_TESTING "Build unit tests" ON)
option(BUILD_SIMULATOR "Build FM:6 hardware simulator" ON)
set(greenup-everest_USE_PYTHON_VENV OFF CACHE BOOL "Use system ev-cli" FORCE)

set(EVEREST_CORE_DIST_DIR "/workspace/everest-core/build/dist"
    CACHE PATH "Path to the everest-core installed dist directory")
set(EVEREST_CORE_SRC_DIR "${EVEREST_CORE_DIST_DIR}/../.."
    CACHE PATH "Path to the everest-core source directory")

set(EVEREST_CORE_CMAKE_DIR "${EVEREST_CORE_SRC_DIR}/cmake")
if(NOT EXISTS "${EVEREST_CORE_CMAKE_DIR}/everest-generate.cmake")
    message(FATAL_ERROR
        "Could not locate everest-core CMake scripts at ${EVEREST_CORE_CMAKE_DIR}. "
        "Pass -DEVEREST_CORE_DIST_DIR=/path/to/everest-core/build/dist")
endif()
list(APPEND CMAKE_PREFIX_PATH "${EVEREST_CORE_SRC_DIR}/build/_deps/everest-cmake-src")

set(EVEREST_SCHEMA_DIR "${EVEREST_CORE_DIST_DIR}/share/everest/schemas")
set(EV_PROJECT_INFO_SOURCE_DIR "${EVEREST_CORE_SRC_DIR}/lib/everest/project_info")

find_package(fmt REQUIRED PATHS "${EVEREST_CORE_DIST_DIR}" NO_DEFAULT_PATH)
find_package(ryml REQUIRED PATHS "${EVEREST_CORE_DIST_DIR}" NO_DEFAULT_PATH)
find_package(nlohmann_json QUIET)
if(NOT nlohmann_json_FOUND)
    file(GLOB _NLOHMANN_CPM_INC "$ENV{HOME}/.cache/CPM/nlohmann_json/*/nlohmann_json/include")
    if(_NLOHMANN_CPM_INC)
        list(GET _NLOHMANN_CPM_INC 0 _NLOHMANN_INC_DIR)
        add_library(nlohmann_json::nlohmann_json INTERFACE IMPORTED)
        set_target_properties(nlohmann_json::nlohmann_json PROPERTIES
            INTERFACE_INCLUDE_DIRECTORIES "${_NLOHMANN_INC_DIR}"
        )
    else()
        include(FetchContent)
        FetchContent_Declare(nlohmann_json
            URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
        )
        FetchContent_MakeAvailable(nlohmann_json)
    endif()
endif()
find_package(nlohmann_json_schema_validator QUIET)
if(NOT nlohmann_json_schema_validator_FOUND)
    file(GLOB _NLOHMANN_SCHEMA_CPM_INC "$ENV{HOME}/.cache/CPM/nlohmann_json_schema_validator/*/nlohmann_json_schema_validator/src" "${EVEREST_CORE_SRC_DIR}/build/_deps/nlohmann_json_schema_validator-src/src")
    if(_NLOHMANN_SCHEMA_CPM_INC)
        list(GET _NLOHMANN_SCHEMA_CPM_INC 0 _NLOHMANN_SCHEMA_INC_DIR)
    endif()
endif()
find_package(Boost REQUIRED COMPONENTS filesystem log program_options thread)

find_package(everest-cmake 0.7
    COMPONENTS bundling
    PATHS "${EVEREST_CORE_DIST_DIR}/../../../everest-cmake"
    NO_DEFAULT_PATH
)
if(NOT everest-cmake_FOUND)
    find_package(everest-cmake 0.7 COMPONENTS bundling REQUIRED)
endif()

set_property(GLOBAL PROPERTY EVEREST_REQUIRED_EV_CLI_VERSION "0.0.0")
function(ev_register_module_target)
endfunction()
include("${EVEREST_CORE_CMAKE_DIR}/ev-cli.cmake")
include("${EVEREST_CORE_CMAKE_DIR}/everest-generate.cmake")

if(NOT TARGET everest::framework)
    add_library(everest::framework SHARED IMPORTED)
    set_target_properties(everest::framework PROPERTIES
        IMPORTED_LOCATION "${EVEREST_CORE_DIST_DIR}/lib/libframework.so"
        INTERFACE_INCLUDE_DIRECTORIES "${EVEREST_CORE_SRC_DIR}/lib/everest/framework/include;${EVEREST_CORE_DIST_DIR}/../lib/everest/framework/generated;${EVEREST_CORE_SRC_DIR}/lib/everest/log/include;${EVEREST_CORE_SRC_DIR}/lib/everest/timer/include;${EVEREST_CORE_SRC_DIR}/lib/everest/sqlite/include;${EVEREST_CORE_DIST_DIR}/include/everest;${EVEREST_CORE_DIST_DIR}/include;${_NLOHMANN_SCHEMA_INC_DIR}"
        INTERFACE_LINK_LIBRARIES "fmt::fmt;ryml::ryml;nlohmann_json::nlohmann_json;Boost::filesystem;Boost::log;Boost::program_options;Boost::thread"
    )
endif()

# Register everest-core share directory so generated interface headers can be resolved
ev_add_project(
    EV_PROJECT_DIRECTORY "${EVEREST_CORE_DIST_DIR}/share/everest"
    EV_PROJECT_NAME everest-core
    SKIP_DOC_GENERATION
)

ev_add_project(
    EV_PROJECT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    EV_PROJECT_NAME greenup-everest
    SKIP_DOC_GENERATION
)

if(BUILD_SIMULATOR AND NOT TARGET greenup_fm6_sim)
    add_subdirectory(tools/greenup-fm6-sim)
endif()

if(BUILD_TESTING)
    enable_testing()
    add_subdirectory(tests)
endif()
