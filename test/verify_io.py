#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""verify_io.py — 文件 I/O 内建（readFile / writeFile / appendFile / exists）
在 VM 与 native 上行为一致。

脚本按临时目录动态生成，跑完即删；不往仓库里留文件。
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
EKOC = Path(os.environ.get("EKO_BIN") or (ROOT / "interpreter" / "ekoc.exe"))


def run(cmd):
    return subprocess.run(cmd, capture_output=True, text=True,
                          encoding="utf-8", errors="replace")


def main():
    if not EKOC.exists():
        print(f"缺少 {EKOC}，先跑 build.bat", file=sys.stderr)
        return 1
    failed = 0
    with tempfile.TemporaryDirectory(prefix="eko-io-") as tmp:
        tmp = Path(tmp)
        data = (tmp / "data.txt").as_posix()
        missing = (tmp / "missing.txt").as_posix()
        src = (
            f'print(exists("{data}"))\n'
            f'print(writeFile("{data}", "hello"))\n'
            f'print(exists("{data}"))\n'
            f'print(readFile("{data}"))\n'
            f'print(appendFile("{data}", " world"))\n'
            f'print(readFile("{data}"))\n'
            f'print(exists("{missing}"))\n'
            f'print(readFile("{missing}"))\n'
        )
        src_path = tmp / "io.eko"
        src_path.write_text(src, encoding="utf-8")

        vm = run([str(EKOC), str(src_path), "--target=vm", "--no-cache"])
        # 清掉 VM 留下的文件，保证 native 从同一初始状态开始
        (tmp / "data.txt").unlink(missing_ok=True)
        nat_dir = tmp / "nat"
        nat_dir.mkdir()
        run([str(EKOC), str(src_path), "--target=native",
             "--artifacts", str(nat_dir), "--no-cache"])
        # ekoc --target=native 会先跑一次；再清一次，单独跑 exe
        (tmp / "data.txt").unlink(missing_ok=True)
        exes = list(nat_dir.glob("*.native.exe"))
        if not exes:
            print("[FAIL] native 产物缺失")
            return 1
        nat = run([str(exes[0])])

        ok = vm.stdout == nat.stdout
        print(f"[{'PASS' if ok else 'FAIL'}] io: vm/native stdout 一致")
        if not ok:
            failed += 1
            print("  vm  stdout:", vm.stdout.splitlines())
            print("  nat stdout:", nat.stdout.splitlines())

        want_prefix = ["false", "true", "true", "hello", "true", "hello world",
                       "false", "nil"]
        got = vm.stdout.splitlines()
        ok2 = got == want_prefix
        print(f"[{'PASS' if ok2 else 'FAIL'}] io: 输出符合预期")
        if not ok2:
            failed += 1
            print("  want:", want_prefix)
            print("  got :", got)
    print(f"==== 2 checks, {2 - failed} passed / {failed} failed ====")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
