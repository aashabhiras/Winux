cmake_minimum_required(VERSION 3.24)
project(ux VERSION 0.1.0 LANGUAGES CXX)

include(CTest)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/compiler_flags.cmake")

add_subdirectory(libs/ux_core)

if(WIN32)
    add_subdirectory(libs/ux_builtins)
    add_subdirectory(libs/ux_win32)
    add_subdirectory(apps/ux_cli)
else()
    add_subdirectory(apps/ux_wsl_agent)
endif()

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
