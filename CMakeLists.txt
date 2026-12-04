cmake_minimum_required(VERSION 3.18)
project(PCBAutorouter LANGUAGES CXX)

# Enable testing
enable_testing()
include(CTest)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# --- Find and enable CUDA if available ---
find_package(CUDAToolkit)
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

# --- Configure and include wxWidgets from source ---
# Build wxWidgets as a static library to simplify deployment
set(wxBUILD_SHARED OFF)
# We don't need to build the samples or tests
set(wxBUILD_SAMPLES OFF CACHE INTERNAL "wxWidgets Samples")
set(wxBUILD_TESTS OFF CACHE INTERNAL "wxWidgets Tests")

# This builds wxWidgets (used only by the GUI application).
add_subdirectory(lib/wxWidgets-3.3.0)

# Catch2 is header-only and bundled with wxWidgets. It provides the
# Catch2::Catch2 target; tests/TestMain.cpp supplies main().
add_subdirectory(lib/wxWidgets-3.3.0/3rdparty/catch)

# Add our KiCad parser library
add_subdirectory(src/kicad)

# Define our core logic as a library that other targets can link to.
add_subdirectory(src/core)

# Add subdirectories
add_subdirectory(src/gui)

# Command-line tools (route a board, export images).
add_subdirectory(tools)

# Add our tests directory, which will create the test executable.
add_subdirectory(tests)