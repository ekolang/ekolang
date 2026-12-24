#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""把 interpreter/backends/pch/ 下的四个变体头预编译成 .gch。

为什么需要：native 后端每编译一个程序都要 g++ 解析整份 eko_runtime.h。
实测（本机 MinGW-W64 g++ 16.2.0, -O3 -march=native）：
    int main(){return 0;}                      0.22s
    + #include "eko_runtime.h"                 2.66s
    + 命中预编译头                             0.86s

命中条件很苛刻：**命令行选项**和**包含点的宏状态**都必须与生成时一致。
所以宏写在变体头里（见 pch/rt_noexc_nogo.h 的注释），而不是生成代码里。
不一致时 g++ 不会报错，只会退回解析头文件（= 慢，但正确）。这是刻意的
失败模式：漏了、旧了、换了工具链，都只是失去加速，不会编译失败。

用法：
    python tools/build_native_pch.py            # 只补缺失/过期的
    python tools/build_native_pch.py --force    # 全量重建
    python tools/build_native_pch.py --clean    # 删掉 .gch

构建失败**不会**让 build.bat 失败：PCH 是纯优化，没有它一切照旧。
"""
import argparse
import os
import pathlib
import subprocess
import sys
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent
BACKENDS = ROOT / "interpreter" / "backends"
PCH_DIR = BACKENDS / "pch"
RUNTIME = BACKENDS / "eko_runtime.h"

VARIANTS = ["rt_noexc_nogo", "rt_noexc_go", "rt_exc_nogo", "rt_exc_go"]

# 与 interpreter/main.cpp 里 native 编译用的默认 flags 保持一致。
# （用户用 EKO_NATIVE_CXXFLAGS 覆盖时 PCH 会失效 —— 只是慢，不是错。）
FLAGS = ["-std=c++17", "-O3", "-march=native", "-DNDEBUG"]


def out_path(name: str) -> pathlib.Path:
    return PCH_DIR / (name + ".h.gch")


def stale(name: str) -> bool:
    gch = out_path(name)
    if not gch.exists():
        return True
    header = PCH_DIR / (name + ".h")
    newest_src = max(RUNTIME.stat().st_mtime, header.stat().st_mtime)
    return gch.stat().st_mtime < newest_src


def build_one(name: str) -> tuple[bool, str]:
    header = PCH_DIR / (name + ".h")
    gch = out_path(name)
    tmp = PCH_DIR / (name + ".h.gch.tmp")
    cmd = ["g++"] + FLAGS + ["-I", str(BACKENDS),
                            "-x", "c++-header", str(header), "-o", str(tmp)]
    t0 = time.perf_counter()
    try:
        r = subprocess.run(cmd, capture_output=True, text=True,
                           encoding="utf-8", errors="replace")
    except FileNotFoundError:
        return False, "g++ 不在 PATH 里"
    dt = time.perf_counter() - t0
    if r.returncode != 0:
        if tmp.exists():
            tmp.unlink()
        return False, (r.stdout + r.stderr).strip()[-800:]
    os.replace(tmp, gch)
    return True, f"{dt:.2f}s"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--force", action="store_true", help="全部重建")
    ap.add_argument("--clean", action="store_true", help="删除所有 .gch")
    args = ap.parse_args()

    if args.clean:
        n = 0
        for name in VARIANTS:
            gch = out_path(name)
            if gch.exists():
                gch.unlink()
                n += 1
        print(f"[pch] 已删除 {n} 个 .gch")
        return 0

    todo = [n for n in VARIANTS if args.force or stale(n)]
    if not todo:
        print(f"[pch] 四个变体都是最新的，跳过（{PCH_DIR}）")
        return 0

    # 四个并行编译：单个约 5s，串行 20s 对 build.bat 来说太重。
    procs = {}
    for name in todo:
        header = PCH_DIR / (name + ".h")
        tmp = PCH_DIR / (name + ".h.gch.tmp")
        cmd = ["g++"] + FLAGS + ["-I", str(BACKENDS),
                                "-x", "c++-header", str(header), "-o", str(tmp)]
        t0 = time.perf_counter()
        procs[name] = (subprocess.Popen(cmd, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT), t0, tmp)

    ok_all = True
    for name, (p, t0, tmp) in procs.items():
        out, _ = p.communicate()
        dt = time.perf_counter() - t0
        if p.returncode == 0:
            os.replace(tmp, out_path(name))
            print(f"[pch] {name}: ok {dt:.2f}s")
        else:
            ok_all = False
            if tmp.exists():
                try:
                    tmp.unlink()
                except OSError:
                    pass
            msg = (out or b"").decode("utf-8", "replace").strip()[-800:]
            print(f"[pch] {name}: 失败（跳过，native 编译会退回解析头文件）")
            if msg:
                print(msg)

    return 0 if ok_all else 0  # 失败也不影响 build.bat


if __name__ == "__main__":
    sys.exit(main())
