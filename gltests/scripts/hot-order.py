#!/usr/bin/env python3
"""hot-order.py UNSTRIPPED-libgallium.so MAPS SAMPLES > mesa/hot-order.txt
Mangled names of the libgallium functions the phone was running, hottest first, for the linker's
--symbol-ordering-file (mesa/build-android.sh).
  MAPS     for every process: a line "== PID", then its /proc/PID/maps
  SAMPLES  one sample a line: PID TID ADDRESS(hex), as the sampling profiler prints them
LLVM_BIN = folder with llvm-readelf and llvm-nm (default: from PATH)."""
import bisect
import collections
import os
import subprocess
import sys

if len(sys.argv) != 4:
    sys.exit(__doc__)
lib, maps, samples = sys.argv[1:]
run = lambda tool, *a: subprocess.run([os.path.join(os.environ.get("LLVM_BIN", ""), tool), *a, lib],
                                      capture_output=True, text=True, check=True).stdout.splitlines()
seg = [(int(p[1], 16), int(p[2], 16), int(p[4], 16)) for p in map(str.split, run("llvm-readelf", "-lW")) if p and p[0] == "LOAD"]
sym = sorted((int(p[0], 16) & ~1, p[2]) for p in (l.split(None, 2) for l in run("llvm-nm", "--defined-only"))
             if len(p) == 3 and p[1] in "tTwW" and p[2][0] != "$" and "Thunk" not in p[2])
addr = [s[0] for s in sym]
where, pid = collections.defaultdict(list), None
for l in open(maps, errors="replace"):
    if l.startswith("=="):
        pid = l.split()[1]
    elif "gallium" in l:
        p = l.split(); a, b = p[0].split("-")
        where[pid].append((int(a, 16), int(b, 16), int(p[2], 16)))
hot = collections.Counter()
for l in open(samples):
    p = l.split()
    if len(p) != 3:
        continue
    ip = int(p[2], 16)
    for a, b, off in where.get(p[0], []):
        if a <= ip < b:
            f = ip - a + off
            for fo, va, size in seg:
                if fo <= f < fo + size:
                    hot[sym[bisect.bisect_right(addr, f - fo + va) - 1][1]] += 1
for name, _ in hot.most_common():
    print(name)
