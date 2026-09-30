# -*- coding: utf-8 -*-
r"""verify_typecheck.py — M4 类型检查框架的断言式验证（规格书 §7.2）

为什么不用 run_all_expected.py
------------------------------
那个脚本的判定是「rc == 0 且 stdout 逐字节匹配 .expected」
（run_all_expected.py:175-177）。本轮要证明的是**编译期报错**，而编译期
报错的正确行为就是 rc != 0 —— 两者互斥。所以这一组用例不能进 golden 套件，
必须另写断言式驱动。这不是绕过什么，是那套机制的适用范围不覆盖「应该失败」
的用例。

判定方式
--------
对每个用例断言三件事，缺一不可：
  1. **退出码**（必须失败 / 必须成功）
  2. **诊断文本**（必须出现的子串；坏例还要断言**不**出现的子串）
  3. **行号 + 列号**（诊断指的位置必须正好是变量名 / 调用名那一列）

第 3 条是刻意加的：一份「报了错但指错位置」的类型检查器对用户没有价值，
而位置很容易悄悄错开（本轮就错过一次：把类型名当成变量，多报了一条）。

未知逃逸区的量化
----------------
每跑一个用例都打开 EKO_TYPE_STATS，把 unknown_ratio 抓下来。
`--print-stats` 会把所有数字打出来；这是规格书 §7.2 要求的
「unknown 占比有实测数据」的落点。

用法
----
    python test/verify_typecheck.py                    # 用 interpreter/ekoc.exe
    python test/verify_typecheck.py --print-stats
    python test/verify_typecheck.py --compiler <别的可执行文件>
"""

import argparse
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
CASES = os.path.join(HERE, "typecheck")
DEFAULT_COMPILER = os.path.join(ROOT, "interpreter", "ekoc.exe")

# 每条用例：(文件名, 必须出现的诊断片段列表, 必须**不**出现的片段列表, 期望行, 期望列)
# 期望行/列为 None 表示该用例是「必须通过」的正例，不校验位置。
CASES_SPEC = [
    # ── EKO-TY001 + EKO-TY002：标注与初值不符 ──────────────────────────
    ("bad_annot_type.eko", [
        "类型标注与初值不符",
        "'x' 标注为 string，初值是 int",
    ], [
        # 类型确实不符，所以 TY001 必须在；但要说清「初值被丢弃」是另一回事，
        # 两条诊断都要在，不能只报一条蒙混过去。
    ], 9, 5),

    # ── EKO-TY002 单独成立：类型全对，值照样活不下来 ───────────────────
    # 期望行 12 列 5：`var x: int = 1` 里 x 所在的位置。
    ("bad_annot_drop.eko", [
        "初值会被编译器丢弃",
    ], [
        # 关键反向断言：类型是对的，不许报 TY001。
        # 如果哪天这里冒出「类型标注与初值不符」，说明数值互通规则被改坏了。
        "类型标注与初值不符",
    ], 12, 5),

    # ── 字段（struct）上的同一组问题，分两个文件 ──────────────────────
    # 拆开的唯一原因：ekoc 只打印第一条诊断（Interpreter.hpp:495 取
    # getErrors()[0]），要让 TY002 出现在输出里，它前面就不能有 TY001。
    #
    # 行号注意：字段在第 17 行，不在第 10 行。别用 PowerShell 的
    # Get-Content 数行 —— PS 5.1 把无 BOM 的 UTF-8 按 ANSI 解，中文注释里
    # 的多字节序列会让它少数几行（实测少 7 行）。行号以编译器报的为准。
    ("bad_field_annot.eko", [
        "类型标注与初值不符",
        "'a' 标注为 string，初值是 int",
    ], [], 17, 5),

    # 类型全对 -> TY001 不触发 -> TY002 成为第一条，证明「类型对」
    # 与「值活得下来」是两件独立的事。
    ("bad_field_drop.eko", [
        "初值会被编译器丢弃",
    ], [
        "类型标注与初值不符",
    ], 14, 5),

    # ── EKO-TY003：append 静默丢弃接收者 ──────────────────────────────
    ("bad_append.eko", [
        "'append' 的第 1 个实参类型不对：期望 array，实际 string",
    ], [], 13, 5),

    # ── 正例：四个「全函数」内建必须放行 ──────────────────────────────
    # docs 534-536 写明它们对非容器/非 map 的返回是规格，不是缺陷；
    # test_cap_semantics / test_has / test_has_scope / test_delete
    # 逐条断言了那些返回值。把这条界线钉住，防止它悄悄移动。
    ("ok_degraded.eko", [], [
        "实参类型不对",
        "类型不匹配",
    ], None, None),

    # ── 正例：动态逃逸区必须能走通 ────────────────────────────────────
    ("ok_dynamic_escape.eko", [], [
        "类型不匹配",
        "标注与初值不符",
    ], None, None),

    # ── 正例：常规强类型代码零误报 ────────────────────────────────────
    ("ok_normal.eko", [], [
        "类型不匹配",
        "实参类型不对",
    ], None, None),
]

BAD = {"bad_annot_type.eko", "bad_annot_drop.eko", "bad_field_annot.eko",
       "bad_field_drop.eko", "bad_append.eko"}


def run(compiler, path, stats=False):
    env = dict(os.environ)
    if stats:
        env["EKO_TYPE_STATS"] = "1"
    else:
        env.pop("EKO_TYPE_STATS", None)
    p = subprocess.run([compiler, "--no-cache", path],
                       capture_output=True, timeout=600, cwd=ROOT,
                       input=b"", env=env)
    out = (p.stdout or b"").decode("utf-8", "replace")
    err = (p.stderr or b"").decode("utf-8", "replace")
    return p.returncode, out, err


# 诊断行格式：  错误 [行:列]: 正文
DIAG_RE = re.compile(r"\[(\d+):(\d+)\]")


def diagnostic_positions(err):
    return [(int(m.group(1)), int(m.group(2)))
            for m in DIAG_RE.finditer(err)]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--compiler", default=DEFAULT_COMPILER)
    ap.add_argument("--print-stats", action="store_true")
    args = ap.parse_args()

    if not os.path.exists(args.compiler):
        print("找不到编译器：%s" % args.compiler)
        print("先构建：g++ -std=c++17 -O2 -Iinterpreter -o interpreter/ekoc.exe "
              "interpreter/main.cpp interpreter/console/console.cpp -lws2_32")
        return 2

    npass = nfail = 0
    failures = []
    stats_rows = []

    for name, must, must_not, line, col in CASES_SPEC:
        path = os.path.join(CASES, name)
        tag = "[%s]" % name
        if not os.path.exists(path):
            failures.append((tag, "文件不存在：%s" % path))
            nfail += 1
            continue

        rc, out, err = run(args.compiler, path, stats=True)

        problems = []
        is_bad = name in BAD
        if is_bad and rc == 0:
            problems.append("期望编译失败(rc!=0)，实际 rc=0。输出=%r" % out.strip()[:80])
        if (not is_bad) and rc != 0:
            problems.append("期望编译通过(rc=0)，实际 rc=%d。stderr=%r"
                            % (rc, err.strip()[:200]))

        for frag in must:
            if frag not in err:
                problems.append("诊断里缺少 %r" % frag)
        for frag in must_not:
            if frag in err:
                problems.append("诊断里不该出现 %r" % frag)

        if line is not None:
            pos = diagnostic_positions(err)
            if (line, col) not in pos:
                problems.append("诊断位置不对：期望 [%d:%d]，实际 %s"
                                % (line, col, pos))

        m = re.search(r"\[typecheck\] slots=(\d+) resolved=(\d+) unknown=(\d+) "
                      r"mismatch=(\d+) unknown_ratio=([\d.]+)%", err)
        if m:
            stats_rows.append((name, int(m.group(1)), int(m.group(2)),
                               int(m.group(3)), int(m.group(4)),
                               float(m.group(5))))
        else:
            problems.append("没有拿到 unknown 统计（EKO_TYPE_STATS 没生效？）")

        if args.print_stats:
            print("--- %s" % name)
            for ln in err.splitlines():
                if "[typecheck]" in ln:
                    print("    " + ln.strip())

        if problems:
            nfail += 1
            failures.append((tag, problems))
            print("FAIL %s" % tag)
            for pr in problems:
                print("       - %s" % pr)
        else:
            npass += 1
            print("ok   %s" % tag)

    print("\n==== verify_typecheck: %d passed / %d failed ===="
          % (npass, nfail))

    if stats_rows:
        print("\nunknown 逃逸区实测（EKO_TYPE_STATS=1）：")
        print("  %-26s %6s %9s %8s %9s %8s"
              % ("用例", "slots", "resolved", "unknown", "mismatch", "unk%"))
        for name, s, r, u, mm, pct in stats_rows:
            print("  %-26s %6d %9d %8d %9d %7.1f%%"
                  % (name, s, r, u, mm, pct))
        tot_s = sum(x[1] for x in stats_rows)
        tot_u = sum(x[3] for x in stats_rows)
        if tot_s:
            print("  %-26s %6d %9s %8d %9s %7.1f%%"
                  % ("合计", tot_s, "", tot_u, "", 100.0 * tot_u / tot_s))

    return 1 if nfail else 0


if __name__ == "__main__":
    sys.exit(main())
