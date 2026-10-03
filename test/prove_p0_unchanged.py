#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""证明「给 verify 加汇总与打印」没有改动任何 P0 的**判定**。

用法（真仓库根目录下）:

    python test\\prove_p0_unchanged.py

它做三件事:

  1. 把 **HEAD 版本**的 `verify_expected_manifest.py` 从 git 里取出，以另一个
     文件名放进**同一个 `test/` 目录**跑一遍。这样两版的 `ROOT`/`HERE`
     解析结果完全相同（同一批 .expected、同样的 CRLF 上下文），差别的只有代码。
     临时文件用完立刻删，不覆盖任何东西、不碰真清单。
  2. 从两版 stdout 里抽出所有问题行，比对两个**集合**。
  3. **断言两侧都非空**才允许输出「未变」。

  第 3 步不是客套。它防的是一种假通过:把**脚本源码行**喂给一个找**输出行**
  的正则，两侧都返回 0 条，然后函数照样打印「✅ 逐条完全相同」。
  **空集恒等于空集 —— 这是最危险的一种假通过,能从零数据里造出一个绿色的对勾。**
  （2026-10-03 实测踩过。所以本脚本在两侧为空时**直接判失败并退 2**。）

判据:

  · 两版**独立**问题行（去掉「明细」展开行）逐条、逐序完全相同
  · 两版**全部** `[P0]` 行数相同
  · HEAD 版**没有**自报总数（这正是要修的缺陷），当前版有
  · 当前版自报的独立 P0 数与原始行数，能被 stdout 里 grep 标记的次数对上

退出码: 0 = 未变且自检全过; 2 = 有差异 / 任一断言失败（**包括两侧为空**）。
"""
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SCRIPT = os.path.join(HERE, "verify_expected_manifest.py")
PROBE = os.path.join(HERE, "_probe_head_baseline.py")
MARK_P0 = "[P0]"
MARK_P1 = "[P1]"
DETAIL = re.compile(r"^\[P0\] 明细 ")      # 明细展开行：排版，不是独立问题

# 空集恒等于空集 → 假通过。两侧都必须非空，否则不许说「未变」。
MIN_SIDE = 1


def _out(run):
    return run.stdout.decode("utf-8", "replace")


def run_current():
    return _out(subprocess.run([sys.executable, SCRIPT], capture_output=True,
                               cwd=ROOT))


def run_head():
    """在同一个 test/ 目录里跑 HEAD 版本 —— ROOT/HERE 解析结果与当前版相同。"""
    src = subprocess.run(["git", "cat-file", "blob",
                          "HEAD:test/verify_expected_manifest.py"],
                         capture_output=True, cwd=ROOT).stdout
    if not src:
        raise SystemExit("取不到 HEAD 版本（git cat-file 失败）")
    with open(PROBE, "wb") as f:
        f.write(src)
    try:
        return _out(subprocess.run([sys.executable, PROBE], capture_output=True,
                                   cwd=ROOT))
    finally:
        # 立刻删 —— 不许把这个探针留在仓库里
        try:
            os.remove(PROBE)
        except OSError:
            pass


def p0_lines(txt):
    """stdout 里真正出现的、以 P0 标记开头的行（排版后的整行）。"""
    return [l.strip() for l in txt.split("\n") if l.strip().startswith(MARK_P0)]


def independent(txt):
    return [x for x in p0_lines(txt) if not DETAIL.match(x)]


def p1_lines(txt):
    return [l.strip() for l in txt.split("\n") if l.strip().startswith(MARK_P1)]


def self_reported(txt, label):
    m = re.search(r"独立问题\s+P0 = (\d+)\s+P1 = (\d+)", txt)
    if not m:
        return None
    return int(m.group(1)), int(m.group(2))


def main():
    fails = []

    def chk(desc, got, want, extra=""):
        ok = got == want
        if not ok:
            fails.append(desc)
        print("  [%s] %-42s 实得=%-14s 期望=%-14s %s"
              % ("OK  " if ok else "失败", desc, str(got)[:14], str(want)[:14], extra))

    cur = run_current()
    head = run_head()

    print("=" * 92)
    print("P0 判定未变 —— 判据：两版在同一 test/ 目录跑，问题行集合逐条相同")
    print("=" * 92)
    ci, hi = independent(cur), independent(head)
    print("  HEAD  全部 P0 行 = %d   其中独立问题行 = %d"
          % (len(p0_lines(head)), len(hi)))
    print("  当前  全部 P0 行 = %d   其中独立问题行 = %d"
          % (len(p0_lines(cur)), len(ci)))
    print("  两侧 P1 行:  HEAD = %d   当前 = %d"
          % (len(p1_lines(head)), len(p1_lines(cur))))
    print()

    # ── 假通过防线：两侧都非空才允许比较 ──────────────────────────
    chk("HEAD 侧非空（否则空集恒等于空集＝假通过）", len(hi) >= MIN_SIDE, True,
        "独立问题行 = %d" % len(hi))
    chk("当前侧非空（同上）", len(ci) >= MIN_SIDE, True,
        "独立问题行 = %d" % len(ci))
    if len(hi) < MIN_SIDE or len(ci) < MIN_SIDE:
        print()
        print("  !! 至少一侧为空 —— 拒绝输出「未变」。")
        print("     空集恒等于空集，这种比较能从零数据里造出一个绿色的对勾。")
        return 2
    print()

    chk("独立问题行逐条完全相同（逐条、逐序）", ci, hi, "list == list")
    if ci != hi:
        for i, (a, b) in enumerate(zip(hi, ci)):
            if a != b:
                print("      第 %d 条不同:" % (i + 1))
                print("        HEAD : %s" % a[:140])
                print("        当前 : %s" % b[:140])
        if len(hi) != len(ci):
            extra = ci[len(hi):] or hi[len(ci):]
            print("      条数不同，多出: %s" % [x[:100] for x in extra])

    chk("全部 P0 行数相同（含明细）", len(p0_lines(cur)), len(p0_lines(head)))
    chk("只在 HEAD 有的问题行", sorted(set(p0_lines(head)) - set(p0_lines(cur))), [])
    chk("只在当前有的问题行", sorted(set(p0_lines(cur)) - set(p0_lines(head))), [])

    print()
    print("  -- 自报总数：HEAD 没有是**预期**，不是失败 --")
    chk("HEAD 版无自报总数（正是要修的缺陷）",
        "独立问题  P0 =" in head, False)
    chk("当前版有自报总数", "独立问题  P0 =" in cur, True)
    sr = self_reported(cur, "当前")
    chk("当前自报 (P0, P1)", sr, (35, 4), "摘要块")

    print()
    print("  -- 裁定 1：自述与 grep 必须对账（差一个都不行）--")
    g_p0 = cur.count(MARK_P0)
    g_p1 = cur.count(MARK_P1)
    m0 = re.search(r"P0 原始行数 = (\d+)", cur)
    m1 = re.search(r"P1 原始行数 = (\d+)", cur)
    chk("自述里有 P0 原始行数", bool(m0), True)
    chk("自述里有 P1 原始行数", bool(m1), True)
    if m0:
        chk("grep %s 次数 == 自述 P0 原始行数" % MARK_P0,
            g_p0, int(m0.group(1)), "grep=%d 自述=%d" % (g_p0, int(m0.group(1))))
    if m1:
        chk("grep %s 次数 == 自述 P1 原始行数" % MARK_P1,
            g_p1, int(m1.group(1)), "grep=%d 自述=%d" % (g_p1, int(m1.group(1))))
    chk("自洽复核行无不等号", ("自洽复核" in cur) and ("!!≠!!" not in cur), True)

    print()
    print("=" * 92)
    if fails:
        print("结论: **失败 %d 项** —— %s" % (len(fails), "; ".join(fails)))
        print("=" * 92)
        return 2
    print("结论: P0 判定**逐条未变**（两侧各 %d 条独立问题行，非空已断言）；"
          % len(ci))
    print("      当前版自报 独立 P0 = %d / 原始行 %d，且与 grep 次数一致。"
          % (sr[0] if sr else -1, g_p0))
    print("=" * 92)
    return 0


if __name__ == "__main__":
    sys.exit(main())