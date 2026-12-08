#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
set -eu
app=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$app/../../.." && pwd)
board=${1:?expected qemu_cortex_a9 or pynq_z1}
mode=${2:?expected PIO or ADMA2}
case "$board" in qemu_cortex_a9|pynq_z1) ;; *) exit 2 ;; esac
case "$mode" in PIO|ADMA2) ;; *) exit 2 ;; esac
export ZEPHYR_BASE=${ZEPHYR_BASE:-"$root/zephyr-ws/main-sdhc-adma"}
export ZEPHYR_SDK_INSTALL_DIR=${ZEPHYR_SDK_INSTALL_DIR:-"$root/.tools/zephyr-sdk-1.0.1"}
export PATH="$root/.venv/bin:$ZEPHYR_SDK_INSTALL_DIR/hosttools/sysroots/x86_64-pokysdk-linux/usr/bin:$PATH"
cd "$root/zephyr-ws"
board_root=
if [[ $board == pynq_z1 ]]; then
	board_root=${BOARD_ROOT:-"$root/zephyr-ws/pynq-pr121797"}
fi
west build -b "$board" -d "${SDHC_BUILD_ROOT:-$PWD}/build-sdhc-$board-$mode" "$app" -- \
	-DZephyr_DIR="$ZEPHYR_BASE/share/zephyr-package/cmake" \
	-DBOARD_ROOT="$board_root" \
	-D"CONFIG_XLNX_SDHC_$mode"=y
