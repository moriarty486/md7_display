# The following lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.16)

# Force IDF target to esp32s3 — prevents Eclipse from overriding with a stale target
set(IDF_TARGET "esp32s3" CACHE STRING "IDF Build Target" FORCE)
set(CMAKE_TOOLCHAIN_FILE "$ENV{IDF_PATH}/tools/cmake/toolchain-esp32s3.cmake" CACHE STRING "Toolchain file" FORCE)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

project(hello_world)

# Enable LVGL's built-in NV3007 display driver (no Kconfig entry yet in v9.5)
idf_build_set_property(COMPILE_DEFINITIONS "LV_USE_NV3007=1" APPEND)
idf_build_set_property(COMPILE_DEFINITIONS "LV_USE_GENERIC_MIPI=1" APPEND)
