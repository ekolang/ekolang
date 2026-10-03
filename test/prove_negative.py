#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""否定证明：`prove_p0_unchanged.py` 的「两侧非空」防线**真的会触发**。

用法（真仓库根目录下）:

    python test\\prove_negative.py

## 为什么需要这个文件（2026-10-03 用户裁定）

`prove_p0_unchanged.py` 断言「两侧都非空才允许输出『未变』」。
**一个从没触发过的断言和一个会触发的断言，在盘上看起来一模一样。**
所以这里把一侧 / 两侧喂空，看它是不是真的退 2。

要防的具体假通过：

    把**脚本源码行**喂给一个找**输出行**的正则，两侧都返回 0 条，
    函数照样打印「逐条完全相同」。

**空集恒等于空集 —— 这是最危险的一种假通过：能从零数据里造出一个绿色的对勾。**

## 它与 `--self-test` 的区别（别把两者混为一谈）

  · `--self-test` 第 3 段验的是 `summarize_findings` 的**计数口径**自洽
    （明细展开不计入独立总数、findings 与 meta 等长）。
  · 本文件验的是 `prove_p0_unchanged.py` 的**空集防线**会响。

**两者主体不同** —— 本文件的内容**没有**被折进 `--self-test`，
因为 `--self-test` 根本不会去调 `prove_p0_unchanged.main()`。

退出码: 0 = 三种喂空情形全部被拒; 2 = 有任何一种没被拒（防线是坏的）。
"""
import importlib.util
import io
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PROVE = os.path.join(HERE, "prove_p0_unchanged.py")
PROBE = os.path.join(HERE, "_probe_head_baseline.py")

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

FAILS = []


def _load():
    spec = importlib.util.spec_from_file_location("prove", PROVE)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def case(M, desc, patch_side, expect_rc, must_contain=None,
         must_not_contain=None):
    real_head, real_cur = M.run_head, M.run_current

    def patched_head():
        return "" if patch_side in ("head", "both") else real_head()

    def patched_cur():
        return "" if patch_side in ("cur", "both") else real_cur()

    M.run_head, M.run_current = patched_head, patched_cur
    buf = io.StringIO()
    old = sys.stdout
    sys.stdout = buf
    try:
        rc = M.main()
    finally:
        sys.stdout = old
        M.run_head, M.run_current = real_head, real_cur
    out = buf.getvalue()
    good = (rc == expect_rc)
    if must_contain and must_contain not in out:
        good = False
    if must_not_contain and must_not_contain in out:
        good = False
    if not good:
        FAILS.append(desc)
    print("  [%s] %-38s 退出码=%d 期望=%d"
          % ("OK  " if good else "失败", desc, rc, expect_rc))
    return out


def main():
    print("=" * 92)
    print("否定证明：空集防线必须触发")
    print("  （否则它就是那个能从零数据里造出绿对勾的假通过）")
    print("=" * 92)
    M = _load()

    out1 = case(M, "HEAD 侧喂空 -> 退 2", "head", 2,
                must_contain="拒绝输出「未变」",
                must_not_contain="逐条未变")
    print("      并明说拒绝 = %s"
          % ("是 ✓" if "拒绝输出「未变」" in out1 else "否 ✗"))

    out2 = case(M, "当前侧喂空 -> 退 2", "cur", 2,
                must_contain="拒绝输出「未变」",
                must_not_contain="逐条未变")
    print("      并明说拒绝 = %s"
          % ("是 ✓" if "拒绝输出「未变」" in out2 else "否 ✗"))

    case(M, "两侧都喂空 -> 退 2（最坏情形）", "both", 2,
         must_not_contain="逐条未变")
    print("      两侧皆空时 0 条 == 0 条，**绝不**判为「未变」")

    print()
    resid = os.path.exists(PROBE)
    print("  探针残留: %s" % ("有 ✗" if resid else "无 ✓"))
    if resid:
        FAILS.append("探针残留")

    print()
    print("=" * 92)
    print("否定证明结果: %s"
          % ("全部通过 —— 防线真的会响" if not FAILS
             else "**失败 %d 项** —— %s" % (len(FAILS), "; ".join(FAILS))))
    print("=" * 92)
    return 0 if not FAILS else 2


if __name__ == "__main__":
    sys.exit(main())