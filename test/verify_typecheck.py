# -*- coding: utf-8 -*-
r"""verify_typecheck.py — 类型检查断言的现行口径（2026-11-04 迁移）

为什么不用 run_all_expected.py
------------------------------
那个脚本的判定是「rc == 0 且 stdout 逐字节匹配 .expected」。
本组要证明的是**编译期报错**，而编译期报错的正确行为就是 rc != 0 —— 两者互斥。
所以这一组用例不能进 golden 套件，必须另写断言式驱动。

历史说明（重要）
----------------
本脚本原来写的是 M4 方案里的**目标设计**：Go 风格的 `var x: T = v`、
EKO-TY001/TY002 两段诊断、struct 字段初始化器、以及 EKO_TYPE_STATS 的
`[typecheck] slots=...` 统计输出。这些**从未真正接入**：

  · `var x: T` 冒号标注语言里没有（现在支持的是 `var x <T> = v`）；
  · struct 字段不能带初值；
  · `SemanticAnalyzer::runTypeCheck` 只有声明，没有任何调用点（EKO_TYPE_STATS
    因此永远不输出）。

2026-11-04 起，本脚本改为验证**实际实现**的类型检查：标注与字面量、
已知返回类型的调用、返回类型、形参实参、显式标注变量的赋值、struct 字段
赋值、以及 append 的接收者。仍然逐条断言「退出码 + 诊断文本 + 行列位置」，
不因为它换了口径就放松成「只看得见 rc」。

未知逃逸区的量化
----------------
EKO_TYPE_STATS 当前没有挂载点，所以统计是**有则打印、无则跳过**；
`--print-stats` 只在能拿到统计时输出表格。

用法
----
    python test/verify_typecheck.py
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

# 每条用例：(文件名, 必须出现的诊断片段, 必须**不**出现的片段, 期望行, 期望列)
# 期望行/列为 None 表示该用例是「必须通过」的正例，不校验位置。
CASES_SPEC = [
    # ── 标注与初值不符 ────────────────────────────────────────────────
    ("bad_annot_type.eko", [
        "类型不匹配",
        "'x' 标注为 string",
        "初始值是 int",
    ], [], 7, 5),

    # ── 回归钉子：带标注的声明不再丢弃初值（原 bad_annot_drop）────────
    ("ok_annot_kept.eko", [], ["类型不匹配"], None, None),

    # ── struct 字段：右侧是孤立字面量时按字段声明类型判错 ──────────────
    ("bad_field_annot.eko", [
        "赋值类型不匹配",
        "字段 'P.a'",
        "声明为 string",
    ], [], 14, 7),

    # ── 回归钉子：字段按声明类型赋值可用（原 bad_field_drop）──────────
    ("ok_field_assign.eko", [], ["赋值类型不匹配"], None, None),

    # ── append 的接收者是标量字面量 ──────────────────────────────────
    ("bad_append.eko", [
        "实参类型不匹配",
        "'append' 的第 1 个实参应当是数组",
    ], [], 14, 14),

    # ── 正例：四个「全函数」内建必须放行 ──────────────────────────────
    # docs 534-536 写明它们对非容器/非 map 的返回是规格，不是缺陷；
    # test_cap_semantics / test_has / test_has_scope / test_delete
    # 逐条断言了那些返回值。这条界线不能被 append 的检查顺手移动。
    ("ok_degraded.eko", [], [
        "实参类型不匹配",
        "类型不匹配",
    ], None, None),

    # ── 正例：动态逃逸区必须能走通 ────────────────────────────────────
    ("ok_dynamic_escape.eko", [], [
        "类型不匹配",
        "赋值类型不匹配",
    ], None, None),

    # ── 正例：常规动态代码零误报 ──────────────────────────────────────
    ("ok_normal.eko", [], [
        "类型不匹配",
        "实参类型不匹配",
    ], None, None),
]

BAD = {"bad_annot_type.eko", "bad_field_annot.eko", "bad_append.eko"}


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

        # EKO_TYPE_STATS：当前没有挂载点，有则记录，没有不算失败。
        m = re.search(r"\[typecheck\] slots=(\d+) resolved=(\d+) unknown=(\d+) "
                      r"mismatch=(\d+) unknown_ratio=([\d.]+)%", err)
        if m:
            stats_rows.append((name, int(m.group(1)), int(m.group(2)),
                               int(m.group(3)), int(m.group(4)),
                               float(m.group(5))))

        if args.print_stats and not m:
            print("  （%s 无 [typecheck] 统计：EKO_TYPE_STATS 尚未接入）" % name)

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
