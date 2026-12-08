# Zynq-7000 SMP link audit (build only)

The original `patches/0002-*.patch` is not a standalone SMP port. On
`df7ac29b3886`, stock `samples/hello_world` with that patch, `USE_SWITCH=y`,
`SMP=y`, two CPUs, `PM_CPU_OPS=y` and `FPU=n` links with **weak** `pm_cpu_on`
(`-ENOTSUP`) and without the scheduler IPI capability. Without `USE_SWITCH`,
Kconfig can silently produce a uniprocessor image apart from a warning.

To reproduce the positive control, use a fresh detached checkout of that
revision, the port's west modules/SDK, and the PYNQ-Z1 board checkout at
`a8202b6a9e56`. With absolute `PORT`, `ZEPHYR_BASE` and `BOARD_ROOT` paths:

```sh
git -C "$ZEPHYR_BASE" apply "$PORT"/patches/0002-*.patch
git -C "$ZEPHYR_BASE" apply "$PORT/tests/smp_link/armv7a-ipi.patch"
west build -b pynq_z1 -d build-smp-link "$PORT/tests/smp_link" -- \
  -DZephyr_DIR="$ZEPHYR_BASE/share/zephyr-package/cmake" -DBOARD_ROOT="$BOARD_ROOT"
nm build-smp-link/zephyr/zephyr.elf | grep -E ' (pm_cpu_on|arch_sched_directed_ipi|arch_cpu_start)$'
```

All three symbols should be strong (`T`). This build uses the **existing
application** in `src/zynq7000_smp.c` to supply the CPU1 release hook; it is
deliberately not presented as a standalone upstream driver. The selected
board describes two cores and maps high OCM, including the BootROM mailbox at
`0xfffffff0`. The hook writes the 32-bit entry address, orders the write, and
sends `SEV`. The generic ARM64 spin-table backend is not interchangeable.

For an upstream split: keep SCU and per-core coherency setup, provide the
BootROM CPU-release operation outside the application for applicable dual-core
parts, and justify the scope of the scheduler/directed IPI capability selects.
Do not include the port's AMP vring, relocated vectors, bitstream-specific
GPIO mappings, or shell benchmark. CPU1 wake-up, coherency and IPI delivery
on this revision remain unverified; this audit neither enables nor tests FPU
context sharing.
