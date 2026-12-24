#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""发布包布局自检：把 `ekoc.exe` + `backends/` 拷到空目录，从**另一个 cwd** 跑。

为什么单独一个脚本：native 后端要在运行期调用 g++ 编译生成代码，生成代码里
有一行 `#include "pch/rt_*.h"`。一旦用户拿到的包里没有 `pch/`（老包、手工拷贝、
只放了 eko_runtime.h），native 编译会直接报「找不到头文件」——这种问题在仓库里
永远复现不出来，因为仓库里 `pch/` 一直在。

两种布局都验：

    minimal  只放 eko_runtime.h（**没有** pch/）→ 走 __has_include 兜底，慢但要对
    withpch  连 pch/*.h 一起放（**没有** .gch）→ 走变体头，仍要对

用法：
    python tools/check_release_layout.py            # 两种布局都验
    python tools/check_release_layout.py --keep     # 保留临时目录，便于排查
退出码 0 = 两种布局的 VM / native 输出都正确。
"""
import argparse
import pathlib
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
EKOC = ROOT / "interpreter" / "ekoc.exe"
BACKENDS = ROOT / "interpreter" / "backends"

PROG = (
    'var a = []\n'
    'var i = 0\n'
    'while (i < 200) { a = append(a, i); i = i + 1 }\n'
    'var m = {}\n'
    'm["k"] = len(a)\n'
    'print(len(a), m["k"], string(len(a)) + "!")\n'
)
WANT = "200 200 200!\n"


def build_pkg(base: pathlib.Path, with_pch: bool) -> pathlib.Path:
    pkg = base / ("pkg_" + ("withpch" if with_pch else "minimal"))
    (pkg / "backends").mkdir(parents=True)
    shutil.copy2(EKOC, pkg / "ekoc.exe")
    for p in BACKENDS.iterdir():
        if p.is_file() and p.suffix in (".h", ".hpp"):
            shutil.copy2(p, pkg / "backends" / p.name)
    if with_pch:
        (pkg / "backends" / "pch").mkdir()
        for h in (BACKENDS / "pch").glob("*.h"):
            shutil.copy2(h, pkg / "backends" / "pch" / h.name)
    work = pkg / "user" / "proj"
    work.mkdir(parents=True)
    (work / "hello.eko").write_text(PROG, encoding="utf-8", newline="\n")
    return pkg


def run(pkg: pathlib.Path, args, timeout=600):
    work = pkg / "user" / "proj"
    return subprocess.run([str(pkg / "ekoc.exe")] + args, cwd=str(work),
                          capture_output=True, text=True, encoding="utf-8",
                          errors="replace", timeout=timeout)


def check(with_pch: bool, base: pathlib.Path) -> list[str]:
    pkg = build_pkg(base, with_pch)
    label = "withpch" if with_pch else "minimal"
    fails = []

    r = run(pkg, ["--no-cache", "hello.eko"])
    if r.returncode != 0 or r.stdout != WANT:
        fails.append(f"[{label}] VM 失败 rc={r.returncode} out={r.stdout!r} err={r.stderr[-300:]!r}")

    r = run(pkg, ["--no-cache", "hello.eko", "--target=native", "--artifacts", "art"])
    if r.returncode != 0:
        fails.append(f"[{label}] native 编译失败 rc={r.returncode} "
                     f"{(r.stdout + r.stderr)[-500:]!r}")
    else:
        exe = pkg / "user" / "proj" / "art" / "hello.native.exe"
        if not exe.exists():
            fails.append(f"[{label}] native 产物不存在: {exe}")
        else:
            o = subprocess.run([str(exe)], capture_output=True, text=True,
                               encoding="utf-8", errors="replace")
            if o.returncode != 0 or o.stdout != WANT:
                fails.append(f"[{label}] native 运行失败 rc={o.returncode} "
                             f"out={o.stdout!r} err={o.stderr[-300:]!r}")
    return fails


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--keep", action="store_true", help="保留临时目录")
    args = ap.parse_args()

    if not EKOC.exists():
        print(f"[layout] 找不到 {EKOC}，先 build.bat")
        return 2

    base = pathlib.Path(tempfile.mkdtemp(prefix="eko-layout-"))
    fails = []
    try:
        for with_pch in (False, True):
            fails += check(with_pch, base)
            print(f"[layout] {'withpch' if with_pch else 'minimal'}: "
                  f"{'ok' if not fails else '见下'}")
    finally:
        if args.keep:
            print(f"[layout] 临时目录保留在 {base}")
        else:
            shutil.rmtree(base, ignore_errors=True)

    if fails:
        print("\n[layout] FAIL：")
        for f in fails:
            print("  -", f)
        return 1
    print("[layout] 两种布局（带/不带 pch）VM 与 native 均正确")
    return 0


if __name__ == "__main__":
    sys.exit(main())
