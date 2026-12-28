# SPDX-License-Identifier: GPL-3.0-or-later
# CUFSonde hardware bring-up test: radio chip, RSSI sweep and display on a real board, with no
# network and no saved settings. Build: idf.py -C firmware/bench -B firmware/build/bench build
cmake_minimum_required(VERSION 3.16)
set(PROJECT_VER "0.2.0-dev-bench")
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components")
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(cufsonde_bench)
