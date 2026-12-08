# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.28.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(devcfg_irq)

if(NOT CONFIG_BOARD_QEMU_CORTEX_A9 OR NOT CONFIG_ZYNQ7000_FPGA_IRQ)
  message(FATAL_ERROR "This test requires qemu_cortex_a9 and the DevCfg IRQ patch")
endif()

set_property(SOURCE ${ZEPHYR_BASE}/drivers/fpga/fpga_zynq7000.c
  TARGET_DIRECTORY drivers__fpga
  APPEND PROPERTY COMPILE_OPTIONS -include ${CMAKE_CURRENT_SOURCE_DIR}/model.h)
target_sources(app PRIVATE main.c)
