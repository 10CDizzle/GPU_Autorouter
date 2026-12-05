cmake_minimum_required(VERSION 3.18)
project(PCBAutorouter LANGUAGES CXX)

# Enable testing
enable_testing()
include(CTest)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# --- Find and enable CUDA if available ---
option(AUTOROUTER_USE_CUDA "Build the GPU search if the CUDA toolkit is found" ON)
if(AUTOROUTER_USE_CUDA)
    find_package(CUDAToolkit)
endif()
if(CUDAToolkit_FOUND)
    message(STATUS "Found CUDA Toolkit ${CUDAToolkit_VERSION}. Enabling CUDA language support.")
    # Compile for the GPU(s) in this machine unless told otherwise
    # (e.g. -DCMAKE_CUDA_ARCHITECTURES=89 for an RTX 40xx).
    if(NOT DEFINED CMAKE_CUDA_ARCHITECTURES)
        set(CMAKE_CUDA_ARCHITECTURES native)
    endif()
    enable_language(CUDA)
    set(CMAKE_CUDA_STANDARD 17)
    set(CMAKE_CUDA_STANDARD_REQUIRED ON)
else()
    message(WARNING "CUDA Toolkit not found. Building without CUDA acceleration.")
endif()

# --- The desktop app needs wxWidgets 3.3, built from source in lib/ ---
# Without it (e.g. on CI) the core library, RouteBoard and the tests still build.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/lib/wxWidgets-3.3.0/CMakeLists.txt")
    set(AUTOROUTER_GUI_DEFAULT ON)
else()
    set(AUTOROUTER_GUI_DEFAULT OFF)
endif()
option(AUTOROUTER_BUILD_GUI "Build the wxWidgets desktop app (needs lib/wxWidgets-3.3.0)" ${AUTOROUTER_GUI_DEFAULT})

if(AUTOROUTER_BUILD_GUI)
    # Build wxWidgets as a static library to simplify deployment
    set(wxBUILD_SHARED OFF)
    # We don't need to build the samples or tests
    set(wxBUILD_SAMPLES OFF CACHE INTERNAL "wxWidgets Samples")
    set(wxBUILD_TESTS OFF CACHE INTERNAL "wxWidgets Tests")
    add_subdirectory(lib/wxWidgets-3.3.0)
else()
    message(STATUS "Not building the desktop app (AUTOROUTER_BUILD_GUI is OFF).")
endif()

# Catch2 v2 (single header, Boost Software License), vendored in third_party/.
# tests/TestMain.cpp supplies main().
add_library(Catch2 INTERFACE)
target_include_directories(Catch2 INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/catch2/include)
add_library(Catch2::Catch2 ALIAS Catch2)

# Add our KiCad parser library
add_subdirectory(src/kicad)

# Define our core logic as a library that other targets can link to.
add_subdirectory(src/core)

# The desktop app.
if(AUTOROUTER_BUILD_GUI)
    add_subdirectory(src/gui)
endif()

# Command-line tools (route a board, export images).
add_subdirectory(tools)

# Add our tests directory, which will create the test executable.
add_subdirectory(tests)