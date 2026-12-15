cmake_minimum_required(VERSION 3.21)

# Release builds get their number from the tag CI is about to create, so the
# binary, the package file names and the About box always agree. Local builds
# fall back to 0.0.0 to make "this is not a release" obvious.
set(SWEETPDF_VERSION "0.0.0" CACHE STRING "Version to stamp into the build")
if(NOT SWEETPDF_VERSION MATCHES "^[0-9]+\.[0-9]+\.[0-9]+$")
    message(FATAL_ERROR
        "SWEETPDF_VERSION must be major.minor.patch, got '${SWEETPDF_VERSION}'")
endif()

project(SweetPDF
    VERSION ${SWEETPDF_VERSION}
    DESCRIPTION "All-in-one open source PDF editor"
    HOMEPAGE_URL "https://github.com/foisalislambd/SweetPDF"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(SWEETPDF_ENABLE_OCR "Build OCR support (Tesseract)" ON)
option(SWEETPDF_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

add_library(sweetpdf_warnings INTERFACE)
if(MSVC)
    target_compile_options(sweetpdf_warnings INTERFACE /W4 /permissive-)
    if(SWEETPDF_WARNINGS_AS_ERRORS)
        target_compile_options(sweetpdf_warnings INTERFACE /WX)
    endif()
else()
    target_compile_options(sweetpdf_warnings INTERFACE
        -Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor)
    if(SWEETPDF_WARNINGS_AS_ERRORS)
        target_compile_options(sweetpdf_warnings INTERFACE -Werror)
    endif()
endif()

find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui Widgets Svg Concurrent PrintSupport)
qt_standard_project_setup()

# scripts/build-mupdf.sh installs the current upstream release here. Prefer it
# over the distribution package, which is often a release behind.
if(EXISTS "${CMAKE_SOURCE_DIR}/mupdf/install/include/mupdf/fitz/version.h")
    set(MuPDF_ROOT "${CMAKE_SOURCE_DIR}/mupdf/install" CACHE PATH "MuPDF installation prefix" FORCE)
    unset(MuPDF_INCLUDE_DIR CACHE)
    unset(MuPDF_LIBRARY CACHE)
    unset(MuPDF_THIRD_LIBRARY CACHE)
endif()

# 1.27 is the floor: older releases lack form/link APIs the editor calls.
find_package(MuPDF 1.27 REQUIRED)
# No SQLite dependency of our own: preferences and recent files live in
# QSettings. (A static MuPDF may still pull libsqlite3 in; FindMuPDF links
# it when present.)

if(SWEETPDF_ENABLE_OCR)
    find_package(Tesseract)
    if(NOT Tesseract_FOUND)
        message(WARNING "Tesseract not found - OCR support disabled")
        set(SWEETPDF_ENABLE_OCR OFF)
    endif()
endif()

add_subdirectory(src)

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

include(Packaging)
