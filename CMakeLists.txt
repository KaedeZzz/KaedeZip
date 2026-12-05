cmake_minimum_required(VERSION 3.20)
project(KaedeZip VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

# Find Qt 6 Widgets
find_package(Qt6 REQUIRED COMPONENTS Widgets)

# Find libzip: use pkg-config on Unix (avoids Debian/Ubuntu libzip-dev CMake zipcmp bug),
# and CMake CONFIG package on Windows (vcpkg) or when pkg-config is unavailable.
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(LIBZIP QUIET IMPORTED_TARGET libzip)
endif()

if(TARGET PkgConfig::LIBZIP)
    set(LIBZIP_TARGET PkgConfig::LIBZIP)
else()
    find_package(libzip CONFIG REQUIRED)
    set(LIBZIP_TARGET libzip::zip)
endif()

# Core ZIP engine library (pure C++, no Qt dependency)
add_library(kaedezip_core STATIC
    src/core/ZipArchive.h
    src/core/ZipArchive.cpp
)
target_include_directories(kaedezip_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(kaedezip_core PUBLIC ${LIBZIP_TARGET})

if(MSVC)
    target_compile_options(kaedezip_core PRIVATE /W4 /utf-8)
else()
    target_compile_options(kaedezip_core PRIVATE -Wall -Wextra)
endif()

# Desktop GUI executable
add_executable(KaedeZip WIN32 MACOSX_BUNDLE
    src/main.cpp
    src/ui/MainWindow.h
    src/ui/MainWindow.cpp
)
target_link_libraries(KaedeZip PRIVATE
    kaedezip_core
    Qt6::Widgets
)

if(MSVC)
    target_compile_options(KaedeZip PRIVATE /W4 /utf-8)
else()
    target_compile_options(KaedeZip PRIVATE -Wall -Wextra)
endif()

# Unit tests
enable_testing()
add_executable(test_zip_archive
    tests/test_zip_archive.cpp
)
target_link_libraries(test_zip_archive PRIVATE kaedezip_core)
add_test(NAME ZipArchiveCoreTests COMMAND test_zip_archive)
