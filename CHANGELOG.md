# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [1.3.0] - 2026-12-01

Cross-platform build release: the project now compiles and installs on macOS as
well as Linux, downstream consumption via CMake and pkg-config works again, and
the build no longer requires network access once the dependencies are fetched.

### Added

- **CMake Package Config**: `regeocodeConfig.cmake` and `regeocodeConfigVersion.cmake` are now generated and installed, so downstream projects can use `find_package(regeocode CONFIG REQUIRED)`. The config resolves the public dependencies (`CURL`, `nlohmann_json`) via `find_dependency` and prefers the package's own install prefix for them.
- **Portable Parallelism**: `reverse_geo_batch` now uses `std::for_each(std::execution::par, ...)` when the standard library provides a PSTL backend, and falls back to a `std::thread` worker pool otherwise. Folder processing therefore stays parallel on macOS instead of silently degrading to a serial loop.
- **Test Labels**: The live-API tests (`reverse_geocode_test`, `country_info_test`) are labelled `network` and can be skipped with `ctest -LE network`.

### Changed

- **`nlohmann_json` is a `PUBLIC` dependency**: the installed headers (`re_geocode_core.hpp`, `api_adapter.hpp`, `adapter_*.hpp`) include `<nlohmann/json.hpp>`, so consumers need its include path. Previously it was `PRIVATE`, which broke every consumer on platforms where the header is not in the default search path (e.g. Homebrew on macOS: `/opt/homebrew/include`).
- **`regeocode.pc`** now declares `Requires: libcurl nlohmann_json` instead of `libcurl` alone, so `pkg-config --cflags regeocode` also yields the JSON include path.
- **Dependency pinning**: `inifile-cpp` is pinned to commit `7bb1ec3` instead of the moving `master` branch.
- **Tests** use `std::cout`/`std::setw` instead of `std::println`, so they build with toolchains that do not ship C++23 `<print>` (GCC < 14, Xcode < 16).
- Updated `docs/pkg-config_example.md` to consume `regeocode.pc` directly instead of assembling `libcurl` flags by hand.

### Fixed

- **macOS build**: `cli/`, `tests/` and downstream consumers failed with `'nlohmann/json.hpp' file not found`; `cli/reverse_geo.cpp` failed with `no member named 'par' in namespace 'std::execution'` because Apple's libc++ ships no PSTL backend.
- **Offline builds**: an unpinned `GIT_TAG master` made CMake run `git fetch` on every build, aborting the build when the network was unavailable.
- **`install(EXPORT)`** failed with `requires target "nlohmann_json" that is not in any export set` when `nlohmann_json` was provided via `FetchContent`; the fallback now sets `JSON_Install ON` so the dependency is exported and installable.
- **`country_adapter_test`** failed from the build directory because it opens `data/countries.json` relative to the working directory; the test now runs with `WORKING_DIRECTORY` set to the source tree.
- **Data race in `reverse_geo_batch`**: the timestamp fallback used `std::gmtime`, which returns shared static storage. It now uses `gmtime_r`/`gmtime_s`, which matters now that files are processed by real threads.

### Removed

- Obsolete `src/CMakeLists.txt` and `tests/CMakeLists.txt`. Both were never included by the top-level build and referenced a non-existent `qt_regeocode` target and include directory.

### Known Issues

- **`CountryInfoAdapter` is non-functional**: the RestCountries **v3.1** endpoint it targets has been shut down and now redirects to a deprecation notice (see [#1](https://github.com/Zheng-Bote/geocoding/issues/1)). The successor v5 requires authentication, which `HttpClient` cannot send yet. `country_info_test` therefore fails when run with network access; skip it via `ctest -LE network`.

## [1.2.0] - 2026-04-06

### Added

- **CountryInfoAdapter**: New API-based adapter for [RestCountries](https://restcountries.com/) providing rich country metadata.
- **Dynamic Template Support**: Added `{{ country_code }}` support to URI templates in `ReverseGeocoder`.
- **Enhanced Image Processing (reverse_geo_batch)**:
  - **Auto-Renaming**: Optional `--rename` flag to rename images based on GPS/Exif/File timestamp (`YYYY-MM-DD_hhmmss.ext`).
  - **Title Extraction**: Automatically extracts filename (replacing underscores with spaces) and writes it to `Xmp.dc.title`.
  - **RestCountries Integration**: Fetches and embeds detailed country info (Continent, Cca2/3, Capital) into XMP metadata.
- **Testing**: Added `tests/test_country_info.cpp` to verify RestCountries API integration.

### Changed

- Updated `cli/reverse_geo.cpp` to use `CountryInfoAdapter` instead of local `CountryAdapter` for richer metadata.
- Improved `Coordinates` structure to optionally carry a `country_code`.

## [1.1.0] - 2026-04-04

### Added

- **CountryAdapter**: Introduced a local adapter to fetch country details (name, capital, region, flag) from `data/countries.json` using ISO codes.
- **Image Metadata Enrichment**: Extended `cli/reverse_geo.cpp` to write `Xmp.photoshop.continent` (region) and `Xmp.photoshop.Country` (official/common name) using the new CountryAdapter.
- **Flag URL Support**: Added `flag_url` field to country data, linking to high-quality SVG flag icons.
- **Testing**: Added `tests/test_country_adapter.cpp` to verify local country data lookup.

### Fixed

- **JSON Robustness**: Improved `NominatimAdapter`, `GoogleAdapter`, and `OpenCageAdapter` to safely handle null or missing fields in API responses, preventing potential crashes.

### Changed

- Updated documentation in `README.md` and `docs/adapter/` to include the new Country adapter.

## [1.0.0] - 2026-03-14

### Added

- **Conan Package**: Added `conanfile.py` to support building and installing the library as a Conan package.
- **CMake Improvements**: Updated `CMakeLists.txt` to dynamically find Conan dependencies via `find_package` when available, and added toggles for `BUILD_SHARED_LIBS` and `BUILD_CLI`.

### Changed

- Bumped project version to `1.0.0`.
- Updated homepage URL to `https://github.com/Zheng-Bote/geocoding`.

## [0.1.0] - 2026-02-14

### Added

- **C-API**: Implemented C-compatible API wrapper (`re_geocode_c_api.cpp` and `re_geocode_c_api.h`) for integration with other languages like Python or Rust.
- **Quota Management**:
  - Added `quota_file` parameter to `re-geocode.ini` `[config]` section to allow custom quota file paths.
  - `QuotaManager` is now thread-safe for batch processing.
  - `ReverseGeocoder` constructor now accepts a quota file path.
- **Documentation**:
  - Added Doxygen comments to all header (`.hpp`) and source (`.cpp`) files.
  - Added SPDX license headers to all files.
- **CMake**: `FetchContent` support is now documented.

### Changed

- **Translations**: Translated all German code comments and documentation to English.
- **Refactoring**:
  - Fixed `HttpClient` implementation (added missing constructor/destructor to resolve linker errors).
  - `ConfigLoader` now returns a `Configuration` struct containing both API configs and global settings.
- **Tests**: Standardized header information in `tests/test_reverse_geocode.cpp`.
- **Docs**: Translated `cmake_example.md` and `pkg-config_example.md` to English.

### Fixed

- Linker errors due to missing `HttpClient` implementation.
