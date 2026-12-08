/* SPDX-License-Identifier: Apache-2.0 */
#ifndef TESTS_DEVCFG_IRQ_MODEL_H
#define TESTS_DEVCFG_IRQ_MODEL_H

#include <zephyr/kernel.h>
#include <zephyr/sys/sys_io.h>

uint32_t devcfg_model_read(mm_reg_t addr);
void devcfg_model_write(uint32_t value, mm_reg_t addr);

#define sys_read32(addr) devcfg_model_read(addr)
#define sys_write32(value, addr) devcfg_model_write(value, addr)

#endif
