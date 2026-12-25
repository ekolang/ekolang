#!/usr/bin/env python3
"""静态 List/Array 索引性能基准（CSE + 循环归纳变量范围证明的收益闭环）。

在同一脚本下对比 baseline 编译器 / 当前编译器 / 手写 C++，固定 g++ -O2，
多次运行取中位数，并校验各实现输出一致。

用法（在仓库根运行）：
    python test/bench_index.py [--baseline-ekoc PATH] [--runs 7]

--baseline-ekoc 指向优化前的 ekoc 可执行文件；不传时只测当前编译器与手写 C++。
所有中间文件落在系统临时目录，不污染仓库工作区。
"""
import argparse
import os
import shutil
import statistics
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EKOC = os.path.join(ROOT, "interpreter", "ekoc.exe")
INC = os.path.join(ROOT, "interpreter", "backends")
REPS = 15000
N = 1024

CASES = {
    "arr_point": """struct Point { var x: int = 1; var y: int = 2; }
var pts: Array<Point,__N__> = [__PTS__];
var sum: int = 0;
for (var rep: int = 0; rep < __REPS__; rep = rep + 1) {
    for (var i: int = 0; i < __N__; i = i + 1) {
        sum = sum + pts[i].x + pts[i].y;
    }
}
print(sum);
""",
    "list_point": """struct Point { var x: int = 1; var y: int = 2; }
var pts: List<Point> = [__PTS__];
var sum: int = 0;
for (var rep: int = 0; rep < __REPS__; rep = rep + 1) {
    for (var i: int = 0; i < len(pts); i = i + 1) {
        sum = sum + pts[i].x + pts[i].y;
    }
}
print(sum);
""",
    "list_int": """var xs: List<int> = [__INTS__];
var sum: int = 0;
for (var rep: int = 0; rep < __REPS__; rep = rep + 1) {
    for (var i: int = 0; i < len(xs); i = i + 1) {
        sum = sum + xs[i] + xs[i];
    }
}
print(sum);
""",
}


def eko_sources():
    pts = ", ".join(["Point()"] * N)
    ints = ", ".join([str(i % 100) for i in range(N)])
    rep = {"__N__": str(N), "__REPS__": str(REPS), "__PTS__": pts, "__INTS__": ints}
    return {name: _subst(tpl, rep) for name, tpl in CASES.items()}


def _subst(s, rep):
    for k, v in rep.items():
        s = s.replace(k, v)
    return s


def cpp_sources():
    """手写 C++ 参照：与生成代码同样的 EkoList/EkoStruct 布局，分别带/不带范围检查。"""
    head = ('#include "eko_runtime.h"\n#include <cstdio>\n'
            'struct EkoStruct_Point { double f0 = 1.0; double f1 = 2.0; };\n')
    init = ("    EkoList<EkoStruct_Point> pts;\n"
            "    for (int k = 0; k < %d; ++k) pts.push(EkoStruct_Point{1.0, 2.0});\n" % N)
    guard = ("((long long)(i) >= 0 && (long long)(i) < (long long)pts.len "
             "? pts.ptr.get()[(size_t)(i)] : EkoStruct_Point{})")
    body = ("    double sum = 0.0;\n"
            "    for (int rep = 0; rep < %d; ++rep) {\n"
            "        for (int i = 0; i < %d; ++i) {\n"
            "            auto e = %s;\n"
            "            sum += e.f0 + e.f1;\n"
            "        }\n"
            "    }\n"
            '    printf("%%.0f\\n", sum);\n    return 0;\n}\n')
    return {
        "cpp_checked":   head + "int main() {\n" + init + body % (REPS, N, guard),
        "cpp_unchecked": head + "int main() {\n" + init +
                         body % (REPS, N, "pts.ptr.get()[(size_t)i]"),
    }


def compile_cpp(src, exe, tmp):
    cpp = os.path.join(tmp, os.path.basename(exe) + ".cpp")
    with open(cpp, "w", encoding="utf-8") as f:
        f.write(src)
    r = subprocess.run(["g++", "-std=c++17", "-O2", "-I", INC, "-o", exe, cpp],
                       cwd=ROOT, capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError("g++ failed for %s:\n%s" % (cpp, r.stderr))


def compile_eko(ekoc, src, tag, name, tmp):
    """用 tag 隔离源文件名，避免 baseline/当前编译器覆盖同一 .native.exe。"""
    eko = os.path.join(tmp, "%s_%s.eko" % (tag, name))
    with open(eko, "w", encoding="utf-8") as f:
        f.write(src)
    r = subprocess.run([ekoc, "--target=native", "--no-cache", eko],
                       cwd=ROOT, capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError("ekoc failed (%s, %s):\n%s\n%s" % (tag, name, r.stdout, r.stderr))
    return os.path.splitext(eko)[0] + ".native.exe"


def bench(exe, runs):
    times, out = [], None
    for _ in range(runs):
        t0 = time.perf_counter()
        r = subprocess.run([exe], cwd=ROOT, capture_output=True, text=True)
        times.append((time.perf_counter() - t0) * 1000)
        if r.returncode != 0:
            raise RuntimeError("run failed: %s\n%s" % (exe, r.stderr))
        cur = r.stdout.strip()
        if out is None:
            out = cur
        elif out != cur:
            raise RuntimeError("output mismatch for %s: %s vs %s" % (exe, out, cur))
    return statistics.median(times), min(times), max(times), out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--baseline-ekoc", default=None, help="优化前 ekoc 路径（可选）")
    ap.add_argument("--runs", type=int, default=7, help="每组运行次数，取中位数")
    a = ap.parse_args()
    if a.runs < 3:
        ap.error("--runs must be >= 3")

    tmp = tempfile.mkdtemp(prefix="eko_bench_index_")
    try:
        es, cs = eko_sources(), cpp_sources()
        targets = []
        if a.baseline_ekoc:
            for name, src in es.items():
                targets.append(("base/" + name, compile_eko(a.baseline_ekoc, src, "base", name, tmp)))
        for name, src in es.items():
            targets.append(("opt/" + name, compile_eko(EKOC, src, "opt", name, tmp)))
        for name, src in cs.items():
            exe = os.path.join(tmp, name + ".exe")
            compile_cpp(src, exe, tmp)
            targets.append((name, exe))

        print("%-20s %10s %10s %10s  %s" % ("case", "median ms", "min ms", "max ms", "output"))
        results = {}
        for label, exe in targets:
            med, mn, mx, out = bench(exe, a.runs)
            results[label] = med
            print("%-20s %10.2f %10.2f %10.2f  %s" % (label, med, mn, mx, out[:40]))

        if a.baseline_ekoc:
            print("\n--- 优化后相对 baseline ---")
            for name in es:
                b, o = results["base/" + name], results["opt/" + name]
                print("%-20s %+7.2f%%  (%.2f -> %.2f ms)" %
                      (name, (o - b) / b * 100, b, o))
        print("\n--- 优化后相对手写 C++（带检查 / 无检查）---")
        for name in es:
            o = results["opt/" + name]
            c1, c2 = results["cpp_checked"], results["cpp_unchecked"]
            print("%-20s %+7.2f%% / %+7.2f%%  (C++ %.2f / %.2f ms)" %
                  (name, (o - c1) / c1 * 100, (o - c2) / c2 * 100, c1, c2))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
