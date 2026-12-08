/* SPDX-License-Identifier: Apache-2.0 */
#ifndef TESTS_PL330_FAULT_INJECT_H
#define TESTS_PL330_FAULT_INJECT_H
#include <zephyr/kernel.h>
#include <zephyr/sys/sys_io.h>

void pl330_test_write(uint32_t value, mm_reg_t addr);
#define sys_write32(value, addr) pl330_test_write(value, addr)

#endif
