#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
set -eu
suite=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$suite/../.." && pwd)
export PATH="$root/.venv/bin:$PATH"
export ZEPHYR_BASE=${ZEPHYR_BASE:-"$root/zephyr-ws/issue6-irq"}
export ZEPHYR_SDK_INSTALL_DIR=${ZEPHYR_SDK_INSTALL_DIR:-"$root/.tools/zephyr-sdk-1.0.1"}
exec "$ZEPHYR_BASE/scripts/twister" -T "$suite" -p qemu_cortex_a9/xc7z007s \
	--outdir "${TWISTER_OUT:-$root/zephyr-ws/twister-devcfg-irq}" \
	-x "Zephyr_DIR=$ZEPHYR_BASE/share/zephyr-package/cmake" -i
