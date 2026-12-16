# Phone-side profiling tools (static armv7 binaries, no GL)

Build each with `zig cc -target arm-linux-musleabihf -mcpu=cortex_a8 -O2 -static -o NAME NAME.c`, push to `/t4ram`.

| tool | what it does |
|---|---|
| `sprof SECONDS OUT` | system-wide perf_event cpu-clock sampler (1 kHz), writes `pid tid ip` lines. Resolve on the PC with `/proc/kallsyms` (run `echo 0 > /proc/sys/kernel/kptr_restrict` first, or every kernel address reads 0) and `/proc/PID/maps`. |
| `gemlist PID FD` | lists another process's GEM handles (pidfd_getfd + PRIME export): size and exporter. Found the SurfaceFlinger buffer leak (2026-12-15). |
| `scanpeek` | dumps the buffer the CLCD is scanning (a real screenshot; `screencap` is black with zero-copy). |
| `bufpeek PID` | reports the content bounding box of a process's 640x960 dma-bufs. |
| `rd32 ADDR...` | reads physical words. |
