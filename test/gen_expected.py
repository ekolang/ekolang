#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Regenerate a .expected baseline by running the VM and capturing raw bytes.

PowerShell's Out-String round-trips text through the console codepage, which
mangles CJK (and drops the trailing byte of multi-byte sequences). This writes
the subprocess' stdout straight to disk as UTF-8, so the baseline is exactly
what the program printed.
"""
import os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))
EKO = os.path.join(ROOT, "interpreter", "ekoc.exe")

name = sys.argv[1]
if not name.endswith(".eko"):
    name += ".eko"
src = os.path.join(HERE, name)
r = subprocess.run([EKO, "--no-cache", src], capture_output=True, timeout=30)
out = r.stdout.replace(b"\r\n", b"\n").replace(b"\r", b"\n")
dst = os.path.join(HERE, name[:-4] + ".expected")
with open(dst, "wb") as f:
    f.write(out)
print(f"wrote {dst}  ({len(out)} bytes, exit={r.returncode})")
if r.returncode != 0:
    sys.stderr.write(r.stderr.decode("utf-8", "replace")[:400])
    sys.exit(1)
