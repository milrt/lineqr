# SPDX-FileCopyrightText: 2026 milrt <milrt@proton.me>
# SPDX-License-Identifier: MIT

if(CONFIG_LINEQR)
  zephyr_include_directories(../include)
  zephyr_library_named(lineqr)
  zephyr_library_sources(../src/stream.c ../src/decode.c)
  if(CONFIG_LINEQR_SPEED)
    set_source_files_properties(../src/stream.c PROPERTIES COMPILE_OPTIONS -O2)
  endif()
endif()
