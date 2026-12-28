cmake_minimum_required(VERSION 3.22)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# The version of the firmware. Not version.txt, which ESP-IDF would take first: it holds the number of the last release for
# release-please, also in every development build after it, and those must not count as that release (REQ-0051, docs/UPGRADE.md).
git_describe(PROJECT_VER "${CMAKE_CURRENT_LIST_DIR}")
if(NOT PROJECT_VER)
    set(PROJECT_VER "unknown")
endif()
project(loupedeck-standalone)
