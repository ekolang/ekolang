#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Run every test/*.eko that has a .expected sibling, compare exact stdout.

── 为什么可以让 native 也跑这份基线（而不是只跑 VM）──────────────

在这之前 `.expected` 只钉住 VM，后端一致性由 native_diff.py 单独守。
两者**守的不是同一件事**：

  native_diff.py   比 VM 的输出 vs NATIVE 的输出。
                   两端**错得一样**时它放行 —— 而这恰恰是最危险的一类：
                   两端共享同一个误解时，互相印证等于没验证。
  .expected        是人工审过的黄金文件，**不依赖任何一端的实现**。
                   两端一起错，它照样抓。

所以让 native 也跑这份基线，补的是一条 native_diff 结构上覆盖不到的轴。
代价是每个用例多一次 g++（实测 3.4s，见下），所以默认仍然只跑 VM。

实测（本机 g++ 16.2.0 MinGW-w64，4 个 session 并发时的偏乐观值）：
    VM     0.03s/例   63 例全量约   2s
    NATIVE 3.43s/例   63 例全量约 216s
（native 的耗时几乎全是 g++ 编译，程序本身仍是毫秒级）

为什么 8s 的超时对 native 不够：光编译就 3.4s，慢盘/并发下会顶到 10s+，
再加上被测程序本身的执行时间。所以两个后端必须各给一个超时。
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))
# EKO_BIN 可覆盖编译器路径（主 exe 被别人的差分占用时换一个二进制用）
EKO = os.environ.get("EKO_BIN") or os.path.join(ROOT, "interpreter", "ekoc.exe")

# VM 跑得很快，超时卡的是「挂死」；native 的耗时几乎全在 g++ 上，
# 必须宽松，否则会把「编译慢」误报成「程序挂死」。
TIMEOUT_VM = 8
TIMEOUT_NATIVE = 90

# rc == 0xFFFFFFFF：Windows 上「子进程根本没被启动起来」的标准返回值。
# 实测在 4 个 session 并发编译时撞到过（test_unit02_arith_sub.eko）。
# 不重试的后果是它伪装成语义失败，而且纯属运气 —— 失败集合每轮都不一样。
# native_diff.py 里有同一套处理（_run_with_retry），这里保持一致。
LAUNCH_FAILED = 4294967295


def norm(s):
    return s.replace("\r\n", "\n").replace("\r", "\n")


# 源文件里带这个标记的用例按「内容集合」比，不校验行序。
# `go` 起的协程是真并发，打印顺序天生不确定（test_goroutine.eko 连跑 5 次
# 能拿到 5 种排列）。要求逐行一致等于要求「并发 = 确定性」，那是假的。
# 少了任何一行、或多出一行，排序后仍然会被抓出来。
# 标记是注释，不影响语义。
UNORDERED_MARKERS = ("diff: unordered", "输出顺序无关")


def is_unordered(eko_path):
    try:
        src = open(eko_path, encoding="utf-8", errors="replace").read()
    except OSError:
        return False
    return any(m in src for m in UNORDERED_MARKERS)


# native 侧失败的三种**性质完全不同**的类别，混在一起报会让人误判：
#   PARSE-GAP   native parser 不认这个语法（chan / struct 声明 …）。
#               是「功能没做」，不是「做错了」，归属在前端缺口。
#   COMPILE-FAIL ekoc 生成的 C++ 编译不过（g++ 报错）。是代码生成的缺陷。
#   MISMATCH    程序跑起来了、也正常退出了，但输出与黄金不符。
#               语义层面的不一致 —— 最需要人判断的一类。
# VM 侧只有 MISMATCH 值得细看：VM 挂了通常意味着基线或 VM 有问题。
def classify(rc, stderr, got):
    if rc == 0:
        return "MISMATCH"
    tail = stderr.lower()
    if "语法错误" in stderr or "syntax error" in tail or "unexpected" in tail:
        return "PARSE-GAP"
    if "编译失败" in stderr or "error:" in tail:
        return "COMPILE-FAIL"
    return "ERROR(rc=%s)" % rc


def run_one(path, artifacts, native):
    """跑一个用例，返回 (rc, stdout, stderr)；rc 为字符串 'TIMEOUT' 表示超时。

    LAUNCH_FAILED 时重试一次：那个返回值只说明「进程没起来」，与程序对错无关。
    """
    args = [EKO]
    if native:
        args += ["--target=native", "--artifacts", artifacts]
    args += ["--no-cache", path]
    timeout = TIMEOUT_NATIVE if native else TIMEOUT_VM
    label = "%s %s" % ("NATIVE" if native else "VM", os.path.basename(path))
    last = ("TIMEOUT", "<hung>", "")
    for attempt in (1, 2):
        try:
            r = subprocess.run(args, capture_output=True, text=True, encoding="utf-8",
                               errors="replace", timeout=timeout)
        except subprocess.TimeoutExpired:
            return "TIMEOUT", "<hung>", ""
        if r.returncode != LAUNCH_FAILED:
            return r.returncode, r.stdout, r.stderr
        last = (r.returncode, r.stdout, r.stderr)
        if attempt == 1:
            # 重试过的事实必须打到 stderr：它不该被当成「通过」悄悄吞掉，
            # 但也不该混进 stdout —— 基线比的就是 stdout。
            print("  [retry] %s: 首次 rc=%d（子进程未能启动），重试"
                  % (label, LAUNCH_FAILED), file=sys.stderr)
            time.sleep(1.0)
    return last


def compare(exp, got, unordered):
    if unordered:
        return "\n".join(sorted(exp.split("\n"))), "\n".join(sorted(got.split("\n")))
    return exp, got


def show_diff(tag, exp, got):
    e, g = exp.splitlines(), got.splitlines()
    for i in range(max(len(e), len(g))):
        a = e[i] if i < len(e) else "<missing>"
        b = g[i] if i < len(g) else "<missing>"
        if a != b:
            print("    %s line %d: expected=%r  got=%r" % (tag, i + 1, a, b))


def main():
    ap = argparse.ArgumentParser(
        description="对有 .expected 的用例跑回归。默认只跑 VM（快）；"
                    "--target both 额外让 native 也对同一份黄金文件负责。")
    ap.add_argument("--target", choices=("vm", "native", "both"), default="vm",
                    help="跑哪个后端。both = 两端都跑，并给出四类归因汇总（推荐）")
    ap.add_argument("--only", help="只跑文件名含该子串的用例（排查用）")
    ap.add_argument("--list-classes", action="store_true",
                    help="按失败类别列出用例，不打印逐行差异")
    args = ap.parse_args()

    if not os.path.exists(EKO):
        print("ERROR: ekoc.exe not found"); sys.exit(2)

    names = sorted(f for f in os.listdir(HERE)
                   if f.endswith(".eko") and os.path.exists(os.path.join(HERE, f[:-4] + ".expected")))
    if args.only:
        names = [n for n in names if args.only in n]
    if not names:
        print("没有匹配的用例"); sys.exit(0)

    # native 的产物交给本脚本自己管：用 --artifacts 指定一个临时目录，
    # ekoc 一个字都不会删（目录归调用方），所以清理责任在我们这里。
    # 这也正是 --artifacts 存在的意义 —— 显式落点，不去猜临时目录叫什么。
    artifacts = tempfile.mkdtemp(prefix="eko-expected-") if args.target in ("native", "both") else None

    targets = ["vm", "native"] if args.target == "both" else [args.target]
    # key = (用例, 后端) -> (状态, rc, exp, got, err)
    #   状态 ∈ OK / MISMATCH / PARSE-GAP / COMPILE-FAIL / ERROR / TIMEOUT
    result = {}
    try:
        for name in names:
            path = os.path.join(HERE, name)
            exp_raw = norm(open(os.path.join(HERE, name[:-4] + ".expected"),
                                encoding="utf-8", errors="replace").read())
            unordered = is_unordered(path)
            for t in targets:
                rc, out, err = run_one(path, artifacts, t == "native")
                got = norm(out)
                exp_cmp, got_cmp = compare(exp_raw, got, unordered)
                if rc == 0 and got_cmp == exp_cmp:
                    result[(name, t)] = ("OK", 0, exp_cmp, got_cmp, "")
                elif rc == "TIMEOUT":
                    result[(name, t)] = ("TIMEOUT", rc, exp_cmp, got_cmp, "")
                else:
                    result[(name, t)] = (classify(rc, err, got_cmp), rc, exp_cmp, got_cmp, err)
    finally:
        # 编译失败时 ekoc 刻意保留 .gen.cpp 供定位；这里只管本进程自己建的目录
        if artifacts and os.path.isdir(artifacts):
            shutil.rmtree(artifacts, ignore_errors=True)

    # ── 逐用例输出 ──
    for name in names:
        if args.target == "both":
            sv = result[(name, "vm")][0]
            sn = result[(name, "native")][0]
            if sv == "OK" and sn == "OK":
                continue
            if args.list_classes:
                print("[FAIL] %-28s vm=%-12s native=%s" % (name, sv, sn))
                continue
            print("[FAIL] %-28s vm=%-12s native=%s" % (name, sv, sn))
            for t in targets:
                st, rc, exp_cmp, got_cmp, err = result[(name, t)]
                if st == "OK":
                    continue
                tag = t[:2].upper()
                if st == "TIMEOUT":
                    print("    %s: 程序挂死（%ds 内没退出）"
                          % (tag, TIMEOUT_NATIVE if t == "native" else TIMEOUT_VM))
                    continue
                print("    %s: %s (exit=%s)" % (tag, st, rc))
                # 只有 MISMATCH 才值得打逐行 diff：PARSE-GAP / COMPILE-FAIL 下
                # 程序压根没产出输出，逐行比对的每一行都是
                # "expected=xxx got=<missing>"，纯噪音，把真正的原因淹掉。
                if st == "MISMATCH":
                    show_diff(tag, exp_cmp, got_cmp)
                if err.strip():
                    print("    %s stderr: %s" % (tag, err.strip().splitlines()[0][:160]))
        else:
            t = targets[0]
            st, rc, exp_cmp, got_cmp, err = result[(name, t)]
            if st == "OK":
                continue
            print("[FAIL] %s  (%s, exit=%s)" % (name, st, rc))
            if st == "TIMEOUT":
                print("    program hung (no exit within %ds)"
                      % (TIMEOUT_NATIVE if t == "native" else TIMEOUT_VM))
                continue
            if args.list_classes:
                continue
            if st == "MISMATCH":
                show_diff(t[:2].upper(), exp_cmp, got_cmp)
            if err.strip():
                print("    stderr: %s" % err.strip()[:200])

    # ── 汇总 ──
    print()
    if args.target == "both":
        buckets = {"both-ok": [], "vm-only": [], "vm-bad": [], "both-bad": []}
        for name in names:
            sv, sn = result[(name, "vm")][0], result[(name, "native")][0]
            if sv == "OK" and sn == "OK":
                buckets["both-ok"].append(name)
            elif sv == "OK":
                buckets["vm-only"].append(name)      # <- native 的问题
            elif sn == "OK":
                buckets["vm-bad"].append(name)       # <- VM 的问题，或基线过期
            else:
                buckets["both-bad"].append(name)     # <- 最需要人判断
        for k in ("both-ok", "vm-only", "vm-bad", "both-bad"):
            print("  %-9s %3d" % (k, len(buckets[k])))
        print()
        for k in ("vm-only", "vm-bad", "both-bad"):
            if buckets[k] and not args.list_classes:
                print("  %s:" % k)
                for n in buckets[k]:
                    print("    %-28s vm=%-12s native=%s"
                          % (n, result[(n, "vm")][0], result[(n, "native")][0]))
                print()
        total_bad = sum(len(buckets[k]) for k in ("vm-only", "vm-bad", "both-bad"))
        print("==== %d cases: %d both-ok / %d need attention ===="
              % (len(names), len(buckets["both-ok"]), total_bad))
        return 1 if total_bad else 0

    passed = sum(1 for n in names if result[(n, targets[0])][0] == "OK")
    failed = len(names) - passed
    print("==== %d cases: %d passed / %d failed (%s) ===="
          % (len(names), passed, failed, targets[0]))
    return 1 if failed else 0


sys.exit(main())
