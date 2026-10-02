#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""稳定性判据 v2 —— 替代「连跑 N 次全过就算稳」。

为什么旧判据不成立
------------------
「跑 30 次, 30/30 全过」不是证书。它只说明**这 30 个样本**落在同一个值上,
对任何概率 < 10% 的次模态毫无检出能力：若次模态真实概率 p,
30 次全落在主模态的概率是 (1-p)^30 —— p=0.05 时仍有 0.21。

本判据的做法
------------
**枚举确定性配置网格 + 按输出内容分类, 而不是「等不等于基线」重复采样。**

  1. 确定性轴（穷举, 无统计弱点）
     -gc none / mark-sweep          两套内存策略
     -默认 VM / --optimized         **两套不同的 VM 实现**
     --gc=none 时 --gc-arena-size   1MB / 4MB（改变 arena 布局与分配地址）
     --gc=mark-sweep 时 --max-heap  8MB（人为制造回收压力）
     这些格子走的是**结构上不同的代码路径**。只在其中一格出现的模态
     是被**确定性**抓到的, 不依赖 p 阈值。

  2. 随机轴（每格重复 R 次）
     只用来抓同一格内的调度/时序抖动。

  3. 归一化按「输出顺序敏感与否」分流
     源码声明了 `// diff: unordered` → 比**行多重集**（顺序无关）
     未声明                              → 比**原始字节**（顺序敏感）
     判据直接复用 verify_expected_manifest.is_unordered, 不另发明一套标记名 ——
     同一个程序在两个门禁里一个顺序敏感一个顺序不敏感, 而分歧没有任何地方
     能看得出来, 那才是真正危险的。

判定
----
  modes > 1                → 红 `multimodal`   基线不是确定性的
  modes == 1 且 == 基线     → 绿 `stable`
  modes == 1 且 != 基线     → 红 `mismatch`
  任一次非零退出 / 超时     → 红 `runtime`

检出能力（假阴性）
------------------
  · 在网格内可达的模态：确定性抓到, 概率 1
  · 只在网格内以概率 p 出现的残余模态：漏检概率 (1-p)^(R × 网格格数)
  结论写在报告里, 不靠「跑了 30 次」这种话撑腰。

适用范围
--------
**本判据的标定只对 ekolang 做过**（网格里那几个轴是 ekoc 实际支持的）。
换项目必须重新标定, 不得照搬。

绝不写盘：本脚本只读 .expected 与源码, 不碰清单。
"""
import argparse
import hashlib
import json
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except AttributeError:
    pass

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
TESTDIR = HERE
EKO = os.environ.get("EKO_BIN") or os.path.join(ROOT, "interpreter", "ekoc.exe")

# ── 顺序无关标记：与 verify_expected_manifest / run_all_expected 逐字相同 ──
UNORDERED_MARKERS = ("diff: unordered", "输出顺序无关")
TIMEOUT_S = 120

# ── 确定性配置网格 ─────────────────────────────────────────────────
# 每一格都是结构上不同的 VM 路径。刻意**不含** 65536：
# 实测 --gc-arena-size 65536 直接 0xC0000005 崩, 那是另一个缺陷,
# 混进来会让稳定性判据和崩溃判据纠缠不清。
#
# **`--max-heap` 默认不进网格**, 这是被实测打回来的（2026-10-02）。
# 起因：加上 --max-heap 8M 之后, nogc_oom_adjacent_no_overlap /
# nogc_oom_controlled / nogc_oom_small_block 三个用例各 12 次非零退出,
# 判据报 `runtime` —— 看着像新发现的缺陷, 其实是**我自己的网格造出来的假阳性**。
# 去查 test/nogc_oom_controlled.eko 第 39 行, 白纸黑字：
#     「(3) `--max-heap 8388608` 的那次: rc **必须等于约定值 1**」
# 也就是说, 对 OOM 用例来说 --max-heap **不是中性扰动, 而是���被测对象本身**,
# 约定下的结果就是非零退出。稳定性网格里放一个会改变「测试意图」的轴,
# 等于拿错误的尺子量东西 —— 一个会误报的判据比没有判据更糟。
# 要连 OOM 契约一起查, 显式加 --with-heap-pressure。
GRID_BASE = [
    ("none/def/arena=def",        ["--gc=none", "--no-cache"]),
    ("none/def/arena=1M",         ["--gc=none", "--no-cache", "--gc-arena-size", "1048576"]),
    ("none/def/arena=4M",         ["--gc=none", "--no-cache", "--gc-arena-size", "4194304"]),
    ("none/opt/arena=def",        ["--gc=none", "--no-cache", "--optimized"]),
    ("none/opt/arena=1M",         ["--gc=none", "--no-cache", "--optimized", "--gc-arena-size", "1048576"]),
    ("none/opt/arena=4M",         ["--gc=none", "--no-cache", "--optimized", "--gc-arena-size", "4194304"]),
    ("ms/def/heap=def",           ["--gc=mark-sweep", "--no-cache"]),
    ("ms/opt/heap=def",           ["--gc=mark-sweep", "--no-cache", "--optimized"]),
]
# 会改变「测试意图」的轴, 默认关。见上面的说明。
GRID_HEAP_PRESSURE = [
    ("ms/def/heap=8M",            ["--gc=mark-sweep", "--no-cache", "--max-heap", "8388608"]),
    ("ms/opt/heap=8M",            ["--gc=mark-sweep", "--no-cache", "--optimized", "--max-heap", "8388608"]),
]


def is_unordered(eko_path):
    try:
        src = open(eko_path, encoding="utf-8", errors="replace").read()
    except OSError:
        return False
    return any(m in src for m in UNORDERED_MARKERS)


def normalize(out, unordered):
    """归一化。顺序不敏感 -> 行多重集; 顺序敏感 -> 原始字节。"""
    if not unordered:
        return out
    return b"\n".join(sorted(out.split(b"\n")))


def run_case(eko, cells, reps, jobs):
    """跑一个用例的整个网格。返回 dict。"""
    unordered = is_unordered(eko)
    plan = [(label, args) for label, args in cells for _ in range(reps)]

    def one(args):
        try:
            r = subprocess.run([EKO] + args + [eko], capture_output=True,
                               timeout=TIMEOUT_S, cwd=ROOT)
        except subprocess.TimeoutExpired:
            return None, "TIMEOUT", None
        except OSError as e:
            return None, "OSERROR:%s" % e, None
        out = r.stdout.replace(b"\r\n", b"\n").replace(b"\r", b"\n")
        if r.returncode != 0:
            return None, "rc=%d" % r.returncode, out
        return normalize(out, unordered), None, out

    with ThreadPoolExecutor(max_workers=jobs) as ex:
        res = list(ex.map(lambda p: one(p[1]), plan))

    modes, bad, raws = {}, [], {}
    for (label, _), (nb, err, raw) in zip(plan, res):
        if err:
            bad.append((label, err))
            continue
        m = modes.setdefault(nb, {"n": 0, "cells": set()})
        m["n"] += 1
        m["cells"].add(label)
        raws.setdefault(nb, set()).add(raw)

    total = sum(m["n"] for m in modes.values())
    exp_path = eko[:-4] + ".expected"
    base_norm = None
    if os.path.exists(exp_path):
        with open(exp_path, "rb") as f:
            base_norm = normalize(
                f.read().replace(b"\r\n", b"\n").replace(b"\r", b"\n"), unordered)

    if bad:
        verdict, why = "runtime", "%d 次非零退出/超时" % len(bad)
    elif len(modes) > 1:
        verdict, why = "multimodal", "归一后出现 %d 种输出" % len(modes)
    elif len(modes) == 0:
        verdict, why = "no-output", "所有运行都失败"
    elif base_norm is None:
        # 没有 .expected 时**不能**判 stable —— 没有东西可比。
        # 但「模态基数 = 1」这个测量本身是有效的，它回答的是另一个问题：
        # 「这个用例抖不抖」。所以单模态 + 无基线 = single-mode：
        # 抖不抖已经测出来了（不抖），对不对还悬着（没有可比的东西）。
        # 这个区分是本轮加的：8 个用例被 round-1 误写进豁免清单，
        # 光标 no-baseline 看不出它们是「缺基线」还是「本身不稳」。
        verdict, why = "single-mode", "单模态，但没有同名 .expected 可比（缺基线，不是抖动）"
    else:
        only = next(iter(modes))
        verdict = "stable" if only == base_norm else "mismatch"
        why = "单模态，与基线%s" % ("一致" if verdict == "stable" else "不一致")

    return {
        "case": os.path.basename(eko), "unordered": unordered,
        "modes": len(modes), "total": total, "bad": bad,
        "raw_forms": max((len(v) for v in raws.values()), default=0),
        "verdict": verdict, "why": why,
        # 每种模态的归一化原文。没有基线时这一项就是「候选基线」：
        # 单模态就能直接拿它去登记，模态 >1 则说明登记任何一条都是错的。
        "mode_text": [
            k.decode("utf-8", errors="replace")
            for k, _ in sorted(modes.items(), key=lambda kv: -kv[1]["n"])
        ],
        "mode_detail": [
            {"n": m["n"], "share": round(m["n"] / total, 4) if total else 0,
             "cells": sorted(m["cells"]), "raw_forms": len(raws.get(k, ()))}
            for k, m in sorted(modes.items(), key=lambda kv: -kv[1]["n"])
        ],
    }


def discover():
    ekos = sorted(f for f in os.listdir(TESTDIR) if f.endswith(".eko"))
    exps = set(f for f in os.listdir(TESTDIR) if f.endswith(".expected"))
    return ([f for f in ekos if f[:-4] + ".expected" in exps],
            [f for f in ekos if f[:-4] + ".expected" not in exps])


def main():
    ap = argparse.ArgumentParser(description="稳定性判据 v2：网格枚举 + 模态集合基数")
    ap.add_argument("--case", action="append", default=None, help="只跑指定用例（可多次）")
    ap.add_argument("--reps", type=int, default=6, help="每格重复次数（默认 6）")
    ap.add_argument("--jobs", type=int, default=12, help="并发进程数（默认 12）")
    ap.add_argument("--cells", type=int, default=0, help="只取前 N 个网格格（0=全部）")
    ap.add_argument("--json", default=None, help="结果写到这个文件")
    ap.add_argument("--quiet", action="store_true", help="只打结论行")
    ap.add_argument("--with-heap-pressure", action="store_true",
                    help="把 --max-heap 8M 的格子也加进来。"
                         "注意：3 个 nogc_oom_* 用例在这两格**约定就是非零退出**"
                         "（见 nogc_oom_controlled.eko:39），会报 runtime —— "
                         "那是契约不是缺陷，要查 OOM 契约请走 run_gc_matrix.py")
    args = ap.parse_args()

    if not os.path.exists(EKO):
        print("找不到被测 exe: %s（设 $env:EKO_BIN）" % EKO)
        return 2

    cells = list(GRID_BASE)
    if args.with_heap_pressure:
        cells += GRID_HEAP_PRESSURE
    if args.cells:
        cells = cells[: args.cells]
    if args.case:
        names = [c if c.endswith(".eko") else c + ".eko" for c in args.case]
    else:
        names, _ = discover()

    ekoc_sha = hashlib.sha256(open(EKO, "rb").read()).hexdigest()
    print("判据 = 网格枚举(%d 格) × 每格 %d 次 | 并发 %d"
          % (len(cells), args.reps, args.jobs))
    print("被测 exe sha256 = %s" % ekoc_sha)
    print("用例数 = %d  总运行数 = %d" % (len(names), len(names) * len(cells) * args.reps))
    print("-" * 72)

    results = []
    for i, n in enumerate(names, 1):
        r = run_case(os.path.join(TESTDIR, n), cells, args.reps, args.jobs)
        results.append(r)
        if not args.quiet:
            print("[%3d/%d] %-38s %-11s 模态=%d raw形态=%-2d 样本=%-4d %s"
                  % (i, len(names), r["case"], r["verdict"], r["modes"],
                     r["raw_forms"], r["total"], r["why"]))
        else:
            print("%-38s %s" % (r["case"], r["verdict"]))

    tally = {}
    for r in results:
        tally[r["verdict"]] = tally.get(r["verdict"], 0) + 1
    print("-" * 72)
    print("合计: " + ", ".join("%s=%d" % (k, v) for k, v in sorted(tally.items())))
    bad = [r for r in results if r["verdict"] != "stable"]
    if bad:
        print("\n非 stable 明细:")
        for r in bad:
            print("  %-38s %-11s %s" % (r["case"], r["verdict"], r["why"]))
            for d in r["mode_detail"][:4]:
                print("      占比 %.3f  raw形态=%d  格=%s"
                      % (d["share"], d["raw_forms"], ",".join(d["cells"])))
            if r["verdict"] == "single-mode":
                # 单模态 = 不抖。既然不抖，把它实测到的那一份输出打出来，
                # 就是「可以拿去登记的候选基线」。本脚本**不写**它。
                t = r["mode_text"][0]
                body = [l for l in t.split("\n") if l.strip()]
                print("      候选基线（%d 行，实测 %d/%d 次都是它，本脚本不落盘）:"
                      % (len(body), r["mode_detail"][0]["n"], r["total"]))
                for l in body[:12]:
                    print("        | %s" % l)
                if len(body) > 12:
                    print("        | ...（还有 %d 行，完整内容见 --json 的 mode_text）"
                          % (len(body) - 12))
    # 假阴性量化
    N = args.reps * len(cells)
    print("\n检出能力（残余模态真实概率 p 时，漏检概率 (1-p)^%d）:" % N)
    print("   " + "  ".join("p=%.2f -> %.4f" % (p, (1 - p) ** N)
                             for p in (0.02, 0.05, 0.10)))
    print("   网格内**确定性可达**的模态：必然抓到, 与 p 无关。")

    if args.json:
        with open(args.json, "w", encoding="utf-8") as f:
            json.dump({"ekoc_sha256": ekoc_sha, "cells": len(cells),
                       "reps": args.reps, "tally": tally, "results": results},
                      f, ensure_ascii=False, indent=2)
        print("结果已写 %s" % args.json)
    return 0 if not bad else 2


if __name__ == "__main__":
    sys.exit(main())