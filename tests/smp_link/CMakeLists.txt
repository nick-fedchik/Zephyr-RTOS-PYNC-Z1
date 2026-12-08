# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.28.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(zynq_smp_link)

if(NOT CONFIG_SMP OR NOT CONFIG_MP_MAX_NUM_CPUS EQUAL 2
   OR NOT CONFIG_SCHED_IPI_SUPPORTED OR NOT CONFIG_ARCH_HAS_DIRECTED_IPIS)
  message(FATAL_ERROR "Expected two-core SMP with scheduler and directed IPIs")
endif()

target_sources(app PRIVATE ${ZEPHYR_BASE}/samples/hello_world/src/main.c
                           ${CMAKE_CURRENT_SOURCE_DIR}/../../src/zynq7000_smp.c)
