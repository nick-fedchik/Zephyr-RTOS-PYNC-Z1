# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.28.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(pl330_fault)
if(NOT CONFIG_BOARD_QEMU_CORTEX_A9 OR NOT CONFIG_DMA_XLNX_ZYNQ_PL330)
  message(FATAL_ERROR "Fault injection is only for the QEMU Zynq PL330")
endif()
set_property(SOURCE ${ZEPHYR_BASE}/drivers/dma/dma_xlnx_zynq_pl330.c
  TARGET_DIRECTORY drivers__dma
  APPEND PROPERTY COMPILE_OPTIONS -include ${CMAKE_CURRENT_SOURCE_DIR}/inject.h)
target_sources(app PRIVATE main.c)
