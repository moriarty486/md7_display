# The following lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.16)

# Force IDF target to esp32s3 — prevents Eclipse from overriding with a stale target
set(IDF_TARGET "esp32s3" CACHE STRING "IDF Build Target" FORCE)
set(CMAKE_TOOLCHAIN_FILE "$ENV{IDF_PATH}/tools/cmake/toolchain-esp32s3.cmake" CACHE STRING "Toolchain file" FORCE)

# The inter-board UART protocol is ONE file shared by all three firmwares
# (Board A, esp_stock_idf_foc, ml_synth_sampler_example).  It lives in the
# sibling md7_protocol component so an opcode can never drift per board.
set(MD7_PROTOCOL_DIR "${CMAKE_CURRENT_LIST_DIR}/../md7_protocol")
if(NOT EXISTS "${MD7_PROTOCOL_DIR}/include/md7_protocol.h")
    message(FATAL_ERROR
        "md7_protocol component not found at ${MD7_PROTOCOL_DIR}.\n"
        "It holds the shared board-to-board protocol header — check out "
        "md7_protocol next to this project.")
endif()
list(APPEND EXTRA_COMPONENT_DIRS "${MD7_PROTOCOL_DIR}")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

project(hello_world)

# Enable LVGL's built-in NV3007 display driver (no Kconfig entry yet in v9.5)
idf_build_set_property(COMPILE_DEFINITIONS "LV_USE_NV3007=1" APPEND)
idf_build_set_property(COMPILE_DEFINITIONS "LV_USE_GENERIC_MIPI=1" APPEND)

# Board A never mounts a filesystem itself — all SD access goes to Board C
# over UART — and this project keeps CONFIG_FATFS_LFN_NONE (exFAT code needs
# long filenames to compile).  Pin FatFs to FAT-only/32-bit LBA so a machine
# whose IDF is patched for exFAT + GPT (Board C needs that, see
# ml_synth_sampler_example/README.md) still builds this project unchanged.
# (idf_build_set_property takes one value per call, hence two lines.)
idf_build_set_property(COMPILE_OPTIONS "-DFF_FS_EXFAT=0" APPEND)
idf_build_set_property(COMPILE_OPTIONS "-DFF_LBA64=0" APPEND)
