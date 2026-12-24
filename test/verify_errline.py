#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""verify_errline.py — 验证运行期错误报出的**源行号**（不是 [0:0]）。

对每个用例：
  · VM：ekoc <file> --target=vm --no-cache
  · native：ekoc <file> --target=native --artifacts <tmp>，再单独跑 exe
两边 stderr 里的 `错误 [行:列]` 必须等于期望行号，且两端一致。
"""
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
EKOC = Path(os.environ.get("EKO_BIN") or (ROOT / "interpreter" / "ekoc.exe"))

CASES = [
    ("call-non-function",
     'func boom() {\n    return bad()\n}\nvar bad = 5\nboom()\n', (2, 5)),
    ("json-parse",
     'var x = json_parse("{bad")\nprint(x)\n', (1, 1)),
    ("nested-call",
     'func inner() {\n    return bad()\n}\n'
     'func outer() {\n    return inner()\n}\n'
     'var bad = 5\nouter()\n', (2, 5)),
]


def run(cmd, cwd=None):
    return subprocess.run(cmd, capture_output=True, text=True,
                          encoding="utf-8", errors="replace", cwd=cwd)


def errline(stderr):
    m = re.search(r"错误 \[(\d+):(\d+)\]", stderr)
    return (int(m.group(1)), int(m.group(2))) if m else None


def run_native(src, work):
    r = run([str(EKOC), str(src), "--target=native",
             "--artifacts", str(work), "--no-cache"])
    exes = list(Path(work).glob("*.native.exe"))
    if not exes:
        return r.returncode, r.stdout, r.stderr
    return run([str(exes[0])])


def main():
    if not EKOC.exists():
        print(f"缺少 {EKOC}，先跑 build.bat", file=sys.stderr)
        return 1
    failed = 0
    with tempfile.TemporaryDirectory(prefix="eko-errline-") as tmp:
        tmp = Path(tmp)
        for name, src, want in CASES:
            case_dir = tmp / name
            case_dir.mkdir()
            src_path = case_dir / (name + ".eko")
            src_path.write_text(src, encoding="utf-8")

            vm = run([str(EKOC), str(src_path), "--target=vm", "--no-cache"])
            nat = run_native(src_path, case_dir)

            vline = errline(vm.stderr)
            nline = errline(nat.stderr)
            ok = (vline == want and nline == want)
            print(f"[{'PASS' if ok else 'FAIL'}] {name}: want {want}, "
                  f"vm={vline}, native={nline}")
            if not ok:
                failed += 1
                print(f"  vm stderr: {vm.stderr.splitlines()[:1]}")
                print(f"  nat stderr: {nat.stderr.splitlines()[:1]}")
    print(f"==== {len(CASES)} cases: {len(CASES) - failed} passed / {failed} failed ====")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
