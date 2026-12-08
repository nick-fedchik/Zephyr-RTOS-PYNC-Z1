# SPDX-License-Identifier: Apache-2.0
"""Run both local QEMU builds against one disposable FAT image; no board access."""

import os
from pathlib import Path
import selectors
import subprocess
import tempfile
import time
import zlib

root = Path(__file__).resolve().parents[3]
ws = root / "zephyr-ws"
base = Path(os.environ.get("ZEPHYR_BASE", ws / "main-sdhc-adma"))
sdk = Path(os.environ.get("ZEPHYR_SDK_INSTALL_DIR", root / ".tools/zephyr-sdk-1.0.1"))
qemu = sdk / "hosttools/sysroots/x86_64-pokysdk-linux/usr/bin/qemu-system-xilinx-aarch64"
dtb = base / "boards/qemu/cortex_a9/fdt-zynq7000s.dtb"


def run(mode, image):
    builds = Path(os.environ.get("SDHC_BUILD_ROOT", ws))
    elf = builds / f"build-sdhc-qemu_cortex_a9-{mode}/zephyr/zephyr.elf"
    cmd = [qemu, "-machine", "arm-generic-fdt-7series", "-dtb", dtb,
           "-device", f"loader,file={elf},cpu-num=0", "-display", "none",
           "-monitor", "none", "-serial", "stdio", "-nic", "none",
           "-drive", f"file={image},format=raw,if=sd,index=0,snapshot=on"]
    output = bytearray()
    with subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as proc:
        try:
            with selectors.DefaultSelector() as sel:
                sel.register(proc.stdout, selectors.EVENT_READ)
                end = time.monotonic() + 30
                while sel.select(max(0, end - time.monotonic())):
                    chunk = os.read(proc.stdout.fileno(), 4096)
                    if not chunk:
                        break
                    output.extend(chunk)
                    if f"PASS {mode} (0)".encode() in output:
                        return True
                    if b"FAIL " in output or time.monotonic() >= end:
                        break
            return False
        finally:
            proc.terminate()
            print(output.decode(errors="replace").strip())


with tempfile.TemporaryDirectory() as tmp:
    image = Path(tmp) / "sd.img"
    with image.open("xb") as f:
        f.truncate(64 * 1024**2)
    sample = Path(tmp) / "TEST.BIN"
    data = (bytes(range(251)) * 5000)[:1048589]
    sample.write_bytes(data)
    print(f"Host reference: bytes={len(data)} crc={zlib.crc32(data):08x}", flush=True)
    subprocess.run(["mkfs.fat", "-F", "16", image], check=True)
    subprocess.run(["mcopy", "-i", image, sample, "::TEST.BIN"], check=True)
    results = [run(mode, image) for mode in ("PIO", "ADMA2")]
    raise SystemExit(0 if all(results) else 1)
