#!/usr/bin/env python3
"""fixmodes.py EXT4_IMAGE DIR -- after `debugfs rdump`, give every file and directory in DIR the exact
mode (incl. setuid/setgid) and owner it has in EXT4_IMAGE. Under fakeroot, rdump's chown() clears the
setuid/setgid bits it set before (su, netcfg, procrank...), and it never chowns symlinks.
Uses `debugfs ls -p` (one debugfs run for the whole tree); run it under the same fakeroot."""
import os
import subprocess
import sys

img, root = sys.argv[1], sys.argv[2]
dirs = ["/"] + ["/" + os.path.relpath(os.path.join(d, n), root)
                for d, ds, _ in os.walk(root) for n in ds]
cmds = "".join(f'ls -p "{d}"\n' for d in dirs)
out = subprocess.run(["debugfs", "-f", "-", img], input=cmds, capture_output=True, text=True).stdout
cur, fixed = None, 0
for line in out.splitlines():
    if line.startswith("debugfs: ls -p "):
        cur = line[len("debugfs: ls -p "):].strip().strip('"')
        continue
    if cur is None or not line.startswith("/"):
        continue
    f = line.split("/")       # ['', inode, mode(octal), uid, gid, name, size, '']
    if len(f) < 7 or f[5] in (".", "..") or f[1] == "0":
        continue
    mode, uid, gid, name = int(f[2], 8), int(f[3]), int(f[4]), f[5]
    p = os.path.join(root, cur.lstrip("/"), name)
    if not os.path.lexists(p):
        continue              # removed on purpose (image/system-remove.txt)
    os.lchown(p, uid, gid)
    if not os.path.islink(p):
        os.chmod(p, mode & 0o7777)
    fixed += 1
print(f"   modes/owners restored on {fixed} entries")
