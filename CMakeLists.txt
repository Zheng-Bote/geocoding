cmake_minimum_required(VERSION 3.25)

# cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
# cmake --build build -j"$(nproc)"

project(regeocode
    VERSION 1.3.0
    DESCRIPTION "C++ Reverse Geocoding Library"
    HOMEPAGE_URL "https://github.com/Zheng-Bote/geocoding"
    LANGUAGES CXX C
)

# C++23 Standard
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

include(FetchContent)

# --- 1. JSON ---
find_package(nlohmann_json QUIET)
if (NOT nlohmann_json_FOUND)
    # JSON_Install ON: without install rules the fetched target is in no export
    # set, so install(EXPORT regeocodeTargets) fails with "requires target
    # nlohmann_json that is not in any export set" - and the installed package
    # config could not resolve find_dependency(nlohmann_json) either.
    set(JSON_Install ON CACHE BOOL "" FORCE)
    set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        json
        GIT_REPOSITORY https://github.com/nlohmann/json.git
        GIT_TAG v3.11.3
    )
    FetchContent_MakeAvailable(json)
endif()

# --- 2. inifile-cpp ---
# Pinned to a commit: 'master' made CMake run "git fetch" on every single
# build, so an offline build failed hard in the FetchContent update step.
FetchContent_Declare(
  inifile-cpp
  GIT_REPOSITORY https://github.com/Rookfighter/inifile-cpp.git
  GIT_TAG 7bb1ec3534768e0d1fd9893d01027468b72af5ec # master, 2024-05-17 (no releases tagged)
)
FetchContent_MakeAvailable(inifile-cpp)

# --- 3. CLI11 ---
find_package(CLI11 QUIET)
if (NOT CLI11_FOUND)
    FetchContent_Declare(
        cli11
        GIT_REPOSITORY https://github.com/CLIUtils/CLI11.git
        GIT_TAG v2.4.1
    )
    FetchContent_MakeAvailable(cli11)
endif()

find_package(CURL REQUIRED)

# pkg-config data for the installed regeocode.pc. Optional: a library-only build
# must not require pkg-config, but when it is present we can advertise the
# header-only JSON dependency correctly. (The BUILD_CLI block below still
# requires pkg-config for exiv2.)
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(NLOHMANN_JSON_PC QUIET nlohmann_json)
endif()

# --- Library (Core) ---

add_library(regeocode
    src/re_geocode_core.cpp
    src/http_client.cpp
    src/adapter_nominatim.cpp
    src/adapter_google.cpp
    src/adapter_opencage.cpp
    src/re_geocode_c_api.cpp
    src/adapter_geonames_timezone.cpp
    src/adapter_geonames_wikipedia.cpp
    src/adapter_openweather.cpp
    src/adapter_pollution.cpp
    src/adapter_bing.cpp
    src/adapter_country_info.cpp
    src/adapter_marea_tides.cpp
    src/adapter_tides.cpp
    src/adapter_seaweather.cpp
    src/adapter_country.cpp
    src/quota_manager.cpp
)

add_library(regeocode::lib ALIAS regeocode)

target_include_directories(regeocode
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${inifile-cpp_SOURCE_DIR}/include
)

# nlohmann_json must be PUBLIC: it is included by the public headers
# (regeocode/api_adapter.hpp, re_geocode_core.hpp, adapter_*.hpp).
# With a PRIVATE link, consumers (CLI, tests, downstream projects) did not get
# the include path and failed with "'nlohmann/json.hpp' file not found" on
# platforms where the header is not in the default search path (e.g. Homebrew
# on macOS: /opt/homebrew/include).
target_link_libraries(regeocode
    PUBLIC
        CURL::libcurl
        nlohmann_json::nlohmann_json
)

set_target_properties(regeocode PROPERTIES
    VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}
    EXPORT_NAME lib
)

# --- CLI Executable ---

option(BUILD_CLI "Build the command line interface" ON)
if(BUILD_CLI)
    add_executable(regeocode-cli cli/main_cli.cpp)
    target_link_libraries(regeocode-cli PRIVATE regeocode::lib CLI11::CLI11)

    find_package(PkgConfig REQUIRED)
    pkg_check_modules(EXIV2 REQUIRED IMPORTED_TARGET exiv2)
    add_executable(reverse_geo_batch cli/reverse_geo.cpp)
    target_link_libraries(reverse_geo_batch PRIVATE regeocode::lib CLI11::CLI11 PkgConfig::EXIV2)
endif()

# libs.txt Generate (timing-safe via GENERATE)
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/libs.txt" 
     CONTENT "$<TARGET_PROPERTY:regeocode,LINK_LIBRARIES>")


# --- Installation ---

include(GNUInstallDirs)

# 1. Targets (Lib + CLI) installieren
if(BUILD_CLI)
    install(TARGETS regeocode regeocode-cli
        EXPORT regeocodeTargets
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
else()
    install(TARGETS regeocode
        EXPORT regeocodeTargets
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
endif()

# 2. Header installieren
install(DIRECTORY include/regeocode
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

# 3. Optional Inja Header (falls benötigt)
install(DIRECTORY include/inja
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    OPTIONAL
)

# 4. CMake Config exportieren
install(EXPORT regeocodeTargets
    FILE regeocodeTargets.cmake
    NAMESPACE regeocode::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/regeocode
)

# 5. Package-Config, damit downstream find_package(regeocode CONFIG) greift
include(CMakePackageConfigHelpers)

configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/regeocodeConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/regeocodeConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/regeocode
)

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/regeocodeConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/regeocodeConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/regeocodeConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/regeocode
)

# --- PKG-CONFIG INTEGRATION (NEU) ---

# .pc Datei aus dem Template generieren
#
# regeocode's public headers include <nlohmann/json.hpp>, so consumers need that
# include path as well. libcurl was already advertised; nlohmann_json is added
# whenever a matching pkg-config module exists. Two cases provide one: a system
# package that ships nlohmann_json.pc, or the FetchContent build above, which
# installs its own .pc into this prefix (JSON_Install ON).
set(REGEOCODE_PC_REQUIRES "libcurl")
if(NLOHMANN_JSON_PC_FOUND OR NOT nlohmann_json_FOUND)
    set(REGEOCODE_PC_REQUIRES "${REGEOCODE_PC_REQUIRES} nlohmann_json")
endif()

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/regeocode.pc.in"
    "${CMAKE_CURRENT_BINARY_DIR}/regeocode.pc"
    @ONLY
)

# .pc Datei an den Standardort installieren (meist /usr/local/lib/pkgconfig)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/regeocode.pc"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/pkgconfig"
)

# --- Tests ---
enable_testing()
# Nur bauen, wenn Test-Datei existiert, um Fehler zu vermeiden, falls Ordner fehlt
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_reverse_geocode.cpp")
    add_executable(test_reverse_geocode tests/test_reverse_geocode.cpp)
    target_link_libraries(test_reverse_geocode PRIVATE regeocode::lib)
    add_test(NAME reverse_geocode_test COMMAND test_reverse_geocode)
    # Queries a live API; skip with: ctest -LE network
    set_tests_properties(reverse_geocode_test PROPERTIES LABELS network)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_country_info.cpp")
    add_executable(test_country_info tests/test_country_info.cpp)
    target_link_libraries(test_country_info PRIVATE regeocode::lib)
    add_test(NAME country_info_test COMMAND test_country_info cn)
    # Queries a live API; skip with: ctest -LE network
    set_tests_properties(country_info_test PROPERTIES LABELS network)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_country_adapter.cpp")
    add_executable(test_country_adapter tests/test_country_adapter.cpp)
    target_link_libraries(test_country_adapter PRIVATE regeocode::lib)
    # The test opens "data/countries.json" relative to the working directory,
    # so it must run from the source tree, not from the build directory.
    add_test(NAME country_adapter_test COMMAND test_country_adapter
             WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
endif()
