# SPDX-FileCopyrightText: 2026 milrt <milrt@proton.me>
# SPDX-License-Identifier: MIT

# Builds the plain library, the tests and the sim. Zephyr uses zephyr/CMakeLists.txt.
cmake_minimum_required(VERSION 3.20)
project(lineqr C)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# To change a parameter, define it for the library and everything that uses it:
#   target_compile_definitions(lineqr PUBLIC LINEQR_WIDTH_MAX=240)
add_library(lineqr STATIC src/stream.c src/decode.c)
target_include_directories(lineqr PUBLIC include)
set_target_properties(lineqr PROPERTIES C_STANDARD 11)

# With add_subdirectory() from another project, we only need the library.
if(NOT PROJECT_IS_TOP_LEVEL)
  return()
endif()

set(CMAKE_C_STANDARD 11)
add_compile_options(-Wall -Wextra)
set(COMMON sim/frame.c sim/render.c third_party/qrcodegen/qrcodegen.c)
include_directories(sim third_party/qrcodegen)

if(EMSCRIPTEN)
  # The demo page has one wasm file per preset in web/app.js: name, width, ring, version.
  foreach(preset "tiny 240 64 5" "default 480 64 20" "wide 640 128 20")
    separate_arguments(p UNIX_COMMAND "${preset}")
    list(GET p 0 name)
    list(GET p 1 width)
    list(GET p 2 ring)
    list(GET p 3 version)
    add_executable(${name} web/wasm.c src/stream.c src/decode.c ${COMMON})
    target_include_directories(${name} PRIVATE include)
    target_compile_definitions(${name} PRIVATE
      LINEQR_WIDTH_MAX=${width} LINEQR_RING=${ring} LINEQR_VERSION_MAX=${version})
    target_link_options(${name} PRIVATE -sSTANDALONE_WASM --no-entry)
    set_target_properties(${name} PROPERTIES SUFFIX .wasm)
  endforeach()
  foreach(file index.html app.js style.css)
    configure_file(web/${file} ${file} COPYONLY)
  endforeach()
  return()
endif()

enable_testing()

add_executable(minimal examples/minimal.c)
target_link_libraries(minimal lineqr)
add_test(NAME minimal COMMAND minimal)

add_executable(lineqr-test tests/test.c ${COMMON})
target_link_libraries(lineqr-test lineqr m)
foreach(suite still moving decode noise)
  add_test(NAME ${suite} COMMAND lineqr-test ${suite})
endforeach()

# The fuzz targets need clang with libFuzzer. The clang from Xcode doesn't have it.
option(LINEQR_FUZZ "Build the fuzz targets" OFF)
if(LINEQR_FUZZ)
  set(FUZZ_FLAGS -g -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all)
  add_executable(fuzz-segments tests/fuzz_segments.c)
  add_executable(fuzz-tracker tests/fuzz_tracker.c src/stream.c src/decode.c)
  foreach(target fuzz-segments fuzz-tracker)
    target_include_directories(${target} PRIVATE include)
    target_compile_options(${target} PRIVATE ${FUZZ_FLAGS})
    target_link_options(${target} PRIVATE ${FUZZ_FLAGS})
  endforeach()
endif()

find_package(SDL3 QUIET)
if(SDL3_FOUND)
  add_executable(lineqr-sim sim/sim.c ${COMMON})
  target_link_libraries(lineqr-sim lineqr SDL3::SDL3 m)
else()
  message(STATUS "SDL3 not found: no lineqr-sim")
endif()
