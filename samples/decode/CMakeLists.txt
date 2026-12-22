# SPDX-FileCopyrightText: 2026 milrt <milrt@proton.me>
# SPDX-License-Identifier: MIT

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(lineqr_decode)

target_sources(app PRIVATE ../../examples/minimal.c)
