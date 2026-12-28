# SPDX-License-Identifier: GPL-3.0-or-later
# CUFSonde firmware. Build through scripts/fw-build.sh, which picks the target profile.
cmake_minimum_required(VERSION 3.16)

if(NOT DEFINED PROJECT_VER)
    set(PROJECT_VER "0.3.0-dev")
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Registry components (main/idf_component.yml) are pinned per chip family, so building one
# target does not rewrite the lock file of the other. Both lock files are committed.
idf_build_set_property(DEPENDENCIES_LOCK dependencies.lock.${IDF_TARGET})
project(cufsonde)
