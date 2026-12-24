#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""性能 / 峰值内存基线（**不在** 137 例语义门禁里，单独跑）。

为什么另立一套：`test/run_all_expected.py` 只比输出逐字节相等，不看时间、
不看内存，也不让 n 变大。2026-11 的一次排查里，语义门禁 137/137 全绿，
但 native 后端 `append` 建 20k 数组会吃 4.1GB 然后 bad_alloc —— 这类问题
只有跑「大数据 + 量时间/内存」才看得见。

用例：test/perf/*.eko（不放 test/ 根目录，主门禁按根目录扫描，不会误收）。
每个用例 VM / native 各跑 reps 次，取**最短时间**和**最大峰值 RSS**。

用法：
    python tools/perf_baseline.py                 # 跑一遍并和 baseline.json 比
    python tools/perf_baseline.py --update        # 重写 baseline.json
    python tools/perf_baseline.py --only append   # 只跑名字含 append 的
    python tools/perf_baseline.py --reps 5

判定（--check 默认开启，有 baseline 时）：
    · 时间 > 基线 × TIME_FACTOR（默认 2.5）  -> FAIL
    · 峰值 > 基线 × MEM_FACTOR（默认 2.0）且差值 > 32MB -> FAIL
基线是本机数值，换机器/换工具链请先 --update。退出码 0 = 全部在阈值内。
"""
import argparse
import ctypes
import ctypes.wintypes as wt
import json
import pathlib
import shutil
import subprocess
import sys
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent
PERF_DIR = ROOT / "test" / "perf"
ART_DIR = PERF_DIR / "_art"
BASELINE = PERF_DIR / "baseline.json"
EKOC = ROOT / "interpreter" / "ekoc.exe"

TIME_FACTOR = 2.5
MEM_FACTOR = 2.0
MEM_SLACK = 32 * 1024 * 1024


# ── 峰值 RSS：PSAPI 的 PeakWorkingSetSize ────────────────────────────────
class PROCESS_MEMORY_COUNTERS(ctypes.Structure):
    _fields_ = [
        ("cb", wt.DWORD),
        ("PageFaultCount", wt.DWORD),
        ("PeakWorkingSetSize", ctypes.c_size_t),
        ("WorkingSetSize", ctypes.c_size_t),
        ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
        ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
        ("PagefileUsage", ctypes.c_size_t),
        ("PeakPagefileUsage", ctypes.c_size_t),
    ]


PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010


def peak_rss_of(pid: int) -> int:
    """刚退出/正在运行的进程的峰值 RSS（字节）。拿不到返回 0。"""
    k32 = ctypes.windll.kernel32
    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if not h:
        return 0
    try:
        pmc = PROCESS_MEMORY_COUNTERS()
        pmc.cb = ctypes.sizeof(pmc)
        if not ctypes.windll.psapi.GetProcessMemoryInfo(
                h, ctypes.byref(pmc), pmc.cb):
            return 0
        return int(pmc.PeakWorkingSetSize)
    finally:
        k32.CloseHandle(h)


def run_once(cmd, cwd) -> tuple[float, int, str]:
    """跑一次，返回 (秒, 峰值字节, 合并输出)。"""
    t0 = time.perf_counter()
    p = subprocess.Popen(cmd, cwd=str(cwd), stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT)
    peak = 0
    while p.poll() is None:
        m = peak_rss_of(p.pid)
        if m > peak:
            peak = m
        time.sleep(0.005)
    out = p.stdout.read().decode("utf-8", "replace") if p.stdout else ""
    dt = time.perf_counter() - t0
    m = peak_rss_of(p.pid)          # 退出后句柄可能已失效，尽力而为
    if m > peak:
        peak = m
    return dt, peak, out


def best_of(cmd, cwd, reps: int) -> tuple[float, int, str]:
    best_t, best_m, out = None, 0, ""
    for _ in range(reps):
        dt, mem, o = run_once(cmd, cwd)
        out = o
        best_t = dt if best_t is None else min(best_t, dt)
        best_m = max(best_m, mem)
    return best_t, best_m, out


def native_exe_for(eko: pathlib.Path) -> pathlib.Path:
    return ART_DIR / (eko.stem + ".native.exe")


def build_native(eko: pathlib.Path) -> tuple[bool, str]:
    exe = native_exe_for(eko)
    if exe.exists() and exe.stat().st_mtime >= eko.stat().st_mtime:
        return True, ""
    ART_DIR.mkdir(parents=True, exist_ok=True)
    r = subprocess.run([str(EKOC), "--no-cache", str(eko), "--target=native",
                        "--artifacts", str(ART_DIR)],
                       cwd=str(ROOT), capture_output=True, text=True,
                       encoding="utf-8", errors="replace")
    if r.returncode != 0 or not exe.exists():
        return False, (r.stdout + r.stderr)[-800:]
    return True, ""


def mib(n: int) -> str:
    return f"{n / (1024 * 1024):8.1f}MB"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--update", action="store_true", help="重写 baseline.json")
    ap.add_argument("--only", default="", help="只跑文件名含该子串的用例")
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--no-check", action="store_true", help="只测不判定")
    args = ap.parse_args()

    if not EKOC.exists():
        print(f"[perf] 找不到 {EKOC}，先 build.bat")
        return 2

    cases = sorted(PERF_DIR.glob("*.eko"))
    if args.only:
        cases = [c for c in cases if args.only in c.name]
    if not cases:
        print("[perf] test/perf/ 下没有用例")
        return 2

    old = {}
    if BASELINE.exists():
        try:
            old = json.loads(BASELINE.read_text(encoding="utf-8")).get("cases", {})
        except Exception:
            old = {}

    rows, fails, new = [], [], {}
    for eko in cases:
        ok, err = build_native(eko)
        if not ok:
            fails.append(f"{eko.name}: native 编译失败 {err[:200]}")
            continue
        vt, vm_mem, vout = best_of([str(EKOC), str(eko)], ROOT, args.reps)
        nt, nat_mem, nout = best_of([str(native_exe_for(eko))], ROOT, args.reps)
        if vout.strip() != nout.strip():
            fails.append(f"{eko.name}: VM/native 输出不一致 "
                         f"{vout.strip()[:40]!r} vs {nout.strip()[:40]!r}")
        base = old.get(eko.name, {})
        status = ""
        if base and not args.no_check and not args.update:
            if vt > base.get("vm_s", 0) * TIME_FACTOR:
                status += " VM时间↑"
                fails.append(f"{eko.name}: VM 时间 {vt:.2f}s > 基线 "
                             f"{base['vm_s']:.2f}s×{TIME_FACTOR}")
            if nt > base.get("native_s", 0) * TIME_FACTOR:
                status += " native时间↑"
                fails.append(f"{eko.name}: native 时间 {nt:.2f}s > 基线 "
                             f"{base['native_s']:.2f}s×{TIME_FACTOR}")
            if vm_mem > base.get("vm_peak", 0) * MEM_FACTOR + MEM_SLACK:
                status += " VM内存↑"
                fails.append(f"{eko.name}: VM 峰值 {mib(vm_mem).strip()} > 基线 "
                             f"{mib(base['vm_peak']).strip()}")
            if nat_mem > base.get("native_peak", 0) * MEM_FACTOR + MEM_SLACK:
                status += " native内存↑"
                fails.append(f"{eko.name}: native 峰值 {mib(nat_mem).strip()} > 基线 "
                             f"{mib(base['native_peak']).strip()}")
        rows.append((eko.name, vt, vm_mem, nt, nat_mem, status))
        new[eko.name] = {"vm_s": round(vt, 4), "vm_peak": vm_mem,
                         "native_s": round(nt, 4), "native_peak": nat_mem,
                         "output": nout.strip()[:120]}

    print(f"{'case':26s} {'vm(s)':>7s} {'vm峰值':>10s} {'nat(s)':>7s} "
          f"{'nat峰值':>10s}  备注")
    for name, vt, vm_mem, nt, nat_mem, st in rows:
        print(f"{name:26s} {vt:7.3f} {mib(vm_mem)} {nt:7.3f} {mib(nat_mem)}  {st}")

    if args.update:
        BASELINE.write_text(json.dumps(
            {"note": "本机基线；换机器/工具链请 --update",
             "generated": time.strftime("%Y-%m-%d %H:%M:%S"),
             "cases": new}, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8", newline="\n")
        print(f"[perf] 基线已写入 {BASELINE}")

    if fails:
        print("\n[perf] 判定 FAIL：")
        for f in fails:
            print("  -", f)
        return 1
    print("\n[perf] 全部在阈值内" if (old and not args.update and not args.no_check)
          else "\n[perf] 无基线/已更新，仅记录")
    return 0


if __name__ == "__main__":
    sys.exit(main())
