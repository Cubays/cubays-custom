cmake_minimum_required(VERSION 3.21)
project(custom LANGUAGES CXX)

# Standalone build: cmake -S . -B build -G "NMake Makefiles" [-DCUBAYS_ROOT=<path to Cubays>]
if(NOT CUBAYS_ROOT)
  set(CUBAYS_ROOT "${CMAKE_CURRENT_LIST_DIR}" CACHE PATH "Folder with cmake/CubaysMod.cmake and sdk/ (this repository)")
endif()
include("${CUBAYS_ROOT}/cmake/CubaysMod.cmake")

cubays_add_mod(custom
  SOURCES
    src/custom.cpp
    src/picker.cpp
    src/hex.cpp
    src/custom_logic.cpp
  LIBS user32 comctl32)

# Pure-logic unit tests (no Cubase): built and executed on every build; any failure fails the build.
add_executable(custom-selftest
  src/hex.cpp
  src/custom_logic.cpp
  tests/hex_test.cpp)
set_target_properties(custom-selftest PROPERTIES
  CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON
  MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
target_include_directories(custom-selftest PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(custom-selftest PRIVATE UNICODE _UNICODE _ITERATOR_DEBUG_LEVEL=0)
target_compile_options(custom-selftest PRIVATE /utf-8 /W3 /permissive-)
add_custom_command(TARGET custom-selftest POST_BUILD
  COMMAND $<TARGET_FILE:custom-selftest>
  COMMENT "Running custom-selftest")
add_dependencies(custom custom-selftest)
