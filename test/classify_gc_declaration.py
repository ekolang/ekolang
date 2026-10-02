#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""分类器:判断每个门禁用例「该不该声明 GC」(即 test/<name>.eko 末尾是否追加 import "gc";)。

把 doc/b04-test-rebuild-plan.md §3.4 那段伪代码变成可执行的判据。
**纯分类器 —— 它不声明、不合成、不改任何字节**,只输出结论 + 命中的具体判据。

────────────────────────────────────────────────────────────────────────────
口径(必须与 run_all_expected.py:149-150 / ci_check.py:148-162 逐字一致)
────────────────────────────────────────────────────────────────────────────
    门禁用例 = test/*.eko 且**存在同名 .expected**

为什么这条口径是硬要求:门禁数字是移动靶(§0.1)。
    2026-10-01 14:0x 期间,本分类器连续三次扫描得到 76 → 78 → 79。
    79 里有 3 个 nogc_* 是几分钟前刚带 golden 加进来的。
所以本脚本**不硬编码任何用例名单**,全部判据从目录状态推导。
加用例不用改本脚本;删用例也不会留下过期的结论。

────────────────────────────────────────────────────────────────────────────
⚠ 三条实测踩过的硬约束(不写下来一定踩,全部已在本脚本里做成自检)
────────────────────────────────────────────────────────────────────────────

1) **cwd 必须能解析到 keywords.json**,否则 7 个用例会假失败。
   机制:interpreter/compiler/Lexer.hpp:817-823 的 config() 用**相对 cwd** 的
   路径找 keywords.json:
       "keywords.json" / "../keywords.json" / "../../keywords.json"
       / "./config/keywords.json" / "config/keywords.json"
   找不到时退回 applyBuiltin(Lexer.hpp:361-377),而那个内置算符表
   (`= == + - * / % > < >= <= != && || ! -> ?`)里**没有 `+= -= *= /= ++ --`**。
   于是 `+=` 被判成「无法识别的字符」。
   实测(本轮,固定基线 exe):
       cwd=ekolang/test  -> 7 个通过
       cwd=<临时目录>      -> 同样 7 个 rc=1
       临时目录里放一份 keywords.json -> 7 个全部恢复 rc=0   ← 因果验证
   ⚠ 与「文件在不在临时目录」**无关**,只与 cwd 有关:
     同一文件、cwd=test 过、cwd=临时目录 就挂。
   ⚠ 所以「复制到临时工作区」这个做法必须搭配 **cwd=ekolang**,
     绝不能把 cwd 设成临时工作区 —— 后者会让 7 个用例假失败。
   本脚本固定 cwd=ROOT,并在开跑前主动按 Lexer.hpp 的候选表自检
   (见 keywords_resolvable()),不自检通过就直接拒绝运行。

2) **临时工作区需要 lib/ 邻居**。test_import / test_native_gaps 会
   import "math",而 math.eko 在 test/lib/math.eko(§3.3 实测)。

3) **必须固定 ekoc.exe 副本并校验 sha256**。并发 session 换
   interpreter/ekoc.exe 会让整轮结论作废。本脚本跑前跑后各校验一次。
   ⚠ 补充实测:该 exe 是**动态链接**的(import libgcc_s_seh-1.dll /
   libstdc++-6.dll / libwinpthread-1.dll),这三个 dll 必须在 exe 旁边或
   PATH 上,否则整个进程起不来、全部用例 rc=0xC0000135。
   看到这个返回码不要当成「用例全挂」——那是编译器没起来。

────────────────────────────────────────────────────────────────────────────
判据(每条都给出「命中的具体规则码」,不只给结论)
────────────────────────────────────────────────────────────────────────────

R1  basename 以 nogc_ 开头                        → 不声明
      它**就是**无 GC 用例,声明了就自相矛盾。          [§3.4 第 1 行]
R2  源码含 import "..." 语句                        → 不声明
      它已经在测 import 路径,加一条会让它同时测两件事。 [§3.4 第 2/3 行]
R3  控制组复现不了基线(rc≠0 或 stdout≠golden)      → 不声明 + 告警
      基线本身坏了,动它之前先修基线。合成任何东西都没有参照物。
R4  `--gc=none` 下 rc≠0                            → 不声明
      这就是「断言依赖编译期错误」的可执行形态(见下)。  [§3.4 第 4 行]
R5  末尾追加 import "gc"; 后状态相对控制组变化      → 不声明
      §3.2 说的唯一约束(文件末行不能处于未闭合结构内)在这里被自动兜住。
R6  命中「并发 / 顺序无关」标记                     → 不声明(软判据)
      run_all_expected.py:61 的 UNORDERED_MARKERS。§3.4 第 5 行说
      「加 import 不改变并发语义,但也无收益」—— 收益无法机器判定,
      「不该声明」只是保守取值,故标 soft。
否则 → 声明

────────────────────────────────────────────────────────────────────────────
关于第三条判据「该用例的断言依赖编译期错误」——为什么不能纯静态判断
────────────────────────────────────────────────────────────────────────────

静态做不到:语法错误 / 语义错误在源码文本上没有可靠区分特征。
    `错误 [2:13]: 期望表达式（遇到 ';'）`            ← test_bad.eko   语法
    `错误 [7:5]: 变量 'arr' 未声明`                 ← test_ast2.eko  语义
两者都是「一行文本 + 一个错误串」,没有任何词法标志能把它们分开。

本脚本给的答案不是「假装能静态判」,而是**换成运行时探针**:
    R4 —— 用 `--gc=none` 跑一遍,rc≠0 就说明这个用例的断言长在
    「arena 下必须编译期报错」这条路径上。而 §0.4 第 4 行已实测:
    **显式声明 GC 会覆盖 `--gc=none`**(collections 11 vs 0)。
    ⇒ 一旦给这种用例声明 GC,本该报的编译错误会静默变成「通过」。
    这是比行号位移严重得多的事:测试从「有断言」变成「没有断言」。

⚠ 实测的重要结论:**R4 在门禁集上恒为 0 命中,而且这是结构性的、不是巧合。**
    门禁用例必须满足 run_all_expected.py:175 的 `rc == 0`,否则永远 FAIL。
    而「断言依赖编译期错误」的用例必然 rc≠0。
    ⇒ 门禁集 ∧ (断言依赖编译期错误) = ∅。
    所以判据 3 只在**门禁之外**才有真实命中。
    本脚本因此有 --include-ungated:把无 golden 的用例一并分类,
    R4 在那里能抓到真的东西(本轮实测 4 个,见报告)。

用法
────────────────────────────────────────────────────────────────────────────
    python test/classify_gc_declaration.py                    # 静态分类,不需要 exe
    python test/classify_gc_declaration.py --probe            # 加跑控制组/arena/追加三组探针
    python test/classify_gc_declaration.py --include-ungated  # 连无 golden 的用例一起分类
    python test/classify_gc_declaration.py --probe --json     # 机器可读
    python test/classify_gc_declaration.py --only nogc_       # 只看某类
退出码:0 = 正常;2 = --strict 且 MANUAL 桶非空;3 = 自检失败(不该继续跑)
"""

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))
EKO = os.environ.get("EKO_BIN") or os.path.join(ROOT, "interpreter", "ekoc.exe")

TIMEOUT = 60
LAUNCH_FAILED = 4294967295

# 与 run_all_expected.py:61 逐字一致 —— 顺序无关的标记。
UNORDERED_MARKERS = ("diff: unordered", "输出顺序无关")

# Lexer.hpp:817-823 的候选表。照抄,不自创。
KEYWORD_CANDIDATES = ("keywords.json", os.path.join("..", "keywords.json"),
                      os.path.join("..", "..", "keywords.json"),
                      os.path.join(".", "config", "keywords.json"),
                      os.path.join("config", "keywords.json"))

# applyBuiltin(Lexer.hpp:373) 的内置算符表 = 「找不到 keywords.json 时」的算符集。
# 差集就是「会让用例假失败」的算符。
BUILTIN_OPS = set("= == + - * / % > < >= <= != && || ! -> ?".split())


# ────────────────────────────────────────────────────────────── 基础工具

def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        h.update(f.read())
    return h.hexdigest()


def norm(s):
    return s.replace("\r\n", "\n").replace("\r", "\n")


def keywords_resolvable(cwd):
    """按 Lexer.hpp:817-823 的候选表判断 cwd 下能否找到 keywords.json。"""
    for c in KEYWORD_CANDIDATES:
        if os.path.isfile(os.path.join(cwd, c)):
            return c
    return None


def strip_code(src):
    """去掉注释与字符串字面量,只留真代码 —— 免得注释里的 import/运算符误报。

    **保留所有换行**:行数与原文件一一对应,否则「命中在第几行」这个输出就是错的。
    字符串字面量整体替换成 `""`(内容留空即可,判定只需要知道「这里有个引号」),
    但字面量内部的换行照样吐出来,保持行号对齐。
    """
    out, i, n = [], 0, len(src)
    while i < n:
        c = src[i]
        if c == "/" and i + 1 < n and src[i + 1] == "/":
            while i < n and src[i] != "\n":
                i += 1
        elif c == "/" and i + 1 < n and src[i + 1] == "*":
            i += 2
            while i + 1 < n and not (src[i] == "*" and src[i + 1] == "/"):
                if src[i] == "\n":
                    out.append("\n")
                i += 1
            i += 2
        elif c in "\"'":
            q = c
            i += 1
            out.append('""')
            while i < n and src[i] != q:
                if src[i] == "\n":
                    out.append("\n")
                i += 2 if src[i] == "\\" else 1
            i += 1
            out.append('""')
        else:
            out.append(c)
            i += 1
    return "".join(out)


# 注意引号里是 * 而不是 +:strip_code() 把字符串内容清空了,清空后是 `import "";`。
# 写成 `[^"]+` 会一个都匹配不上 —— 这是本脚本实测踩到的第一个自身 bug。
RE_IMPORT = re.compile(r'^[ \t]*import\s+"[^"]*"', re.M)


def has_import_stmt(src):
    return bool(RE_IMPORT.search(strip_code(src)))


def missing_ops(src):
    """代码里用到、但 applyBuiltin 兜底表里没有的算符(会让 cwd 跑偏时假失败)。"""
    code = strip_code(src)
    found = set()
    for op in ("+=", "-=", "*=", "/=", "++", "--"):
        if op in code:
            found.add(op)
    return found


def discover():
    """门禁用例 = .eko 且有同名 .expected(与 run_all_expected.py / ci_check.py 同口径)。"""
    eko = sorted(f for f in os.listdir(HERE) if f.endswith(".eko"))
    exp = set(f for f in os.listdir(HERE) if f.endswith(".expected"))
    gated = [f for f in eko if f[:-4] + ".expected" in exp]
    ungated = [f for f in eko if f[:-4] + ".expected" not in exp]
    orphan = sorted(exp - set(f[:-4] + ".expected" for f in eko))
    return eko, gated, ungated, orphan


def compare(exp_text, got, unordered):
    if unordered:
        return ("\n".join(sorted(exp_text.split("\n"))),
                "\n".join(sorted(got.split("\n"))))
    return exp_text, got


def classify_diag(rc, stderr):
    """把 rc≠0 的诊断分成语法 / 语义 —— 只为报告,不影响「不声明」的结论。"""
    tail = stderr.lower()
    if "语法错误" in stderr or "syntax error" in tail or "期望表达式" in stderr \
            or "无法识别的字符" in stderr:
        return "SYNTAX"
    if "未声明" in stderr or "未定义" in stderr or "只能" in stderr \
            or "不能把局部对象" in stderr or "类型" in stderr:
        return "SEMANTIC"
    if "error" in tail:
        return "SEMANTIC?"
    return "OTHER"


def run_eko(path, extra=()):
    """cwd 恒为 ROOT —— 见文件头约束 1。"""
    r = subprocess.run([EKO, "--no-cache", *extra, path], capture_output=True, text=True,
                       encoding="utf-8", errors="replace", timeout=TIMEOUT, cwd=ROOT)
    return r.returncode, norm(r.stdout), norm(r.stderr)


# ────────────────────────────────────────────────────────────── 分类

def classify_static(name, src):
    """不需要 exe 的判据。返回 (verdict, [(rule, reason), ...])。"""
    rules = []
    if name.startswith("nogc_"):
        rules.append(("R1", "basename 以 nogc_ 开头:它就是无 GC 用例,声明即自相矛盾"))
    if has_import_stmt(src):
        lines = [i for i, ln in enumerate(strip_code(src).splitlines(), 1)
                 if RE_IMPORT.search(ln + "\n")]
        rules.append(("R2", "源码已有 import 语句(第 %s 行):再加一条会同时测两件事,失败无法归因"
                       % ",".join(map(str, lines[:5]))))
    if any(m in src for m in UNORDERED_MARKERS):
        rules.append(("R6", "带顺序无关/并发标记(%s):§3.4 说「无收益」,"
                            "收益无法机器判定,取保守值(软判据)"
                       % next(m for m in UNORDERED_MARKERS if m in src)))
    verdict = "NO-DECLARE" if rules else "DECLARE"
    return verdict, rules


def main():
    ap = argparse.ArgumentParser(
        description="判定每个用例该不该声明 GC。默认纯静态;--probe 才跑 ekoc。")
    ap.add_argument("--probe", action="store_true",
                    help="跑控制组 / --gc=none 组 / 末尾追加组,给出证据型结论")
    ap.add_argument("--include-ungated", action="store_true",
                    help="连没有 .expected 的用例一起分类(判据 3 只在那里有真实命中)")
    ap.add_argument("--only", help="只处理文件名含该子串的用例")
    ap.add_argument("--json", action="store_true", help="输出 JSON")
    ap.add_argument("--strict", action="store_true", help="MANUAL 桶非空则 exit 2")
    ap.add_argument("--baseline-sha", default=os.environ.get("EKO_BIN_SHA", ""),
                    help="期望的 ekoc sha256;给了就做跑前跑后校验")
    args = ap.parse_args()

    stamp = time.strftime("%Y-%m-%d %H:%M:%S")

    # ── 自检 1:exe 在不在 ──
    if args.probe and not os.path.isfile(EKO):
        print("ERROR: --probe 需要 ekoc，但 %s 不存在(可用 $EKO_BIN 指定)" % EKO)
        return 3
    # ── 自检 2:cwd 能不能解析 keywords.json ──
    kw = keywords_resolvable(ROOT)
    if args.probe and kw is None:
        print("ERROR: cwd=%s 下按 Lexer.hpp:817-823 的候选表找不到 keywords.json。" % ROOT)
        print("       继续跑会让含 += -= *= /= 的用例假失败(实测 7 个)。拒绝运行。")
        return 3
    # ── 自检 3:exe 指纹 ──
    fp0 = sha256(EKO) if (args.probe and os.path.isfile(EKO)) else None
    if fp0 and args.baseline_sha and fp0 != args.baseline_sha:
        print("ERROR: ekoc sha256 %s != 基线 %s" % (fp0, args.baseline_sha))
        return 3

    eko, gated, ungated, orphan = discover()
    names = list(gated) + (list(ungated) if args.include_ungated else [])
    if args.only:
        names = [n for n in names if args.only in n]

    rows = []
    ws = None
    try:
        if args.probe:
            ws = tempfile.mkdtemp(prefix="eko-classify-")
            lib = os.path.join(HERE, "lib")
            if os.path.isdir(lib):
                shutil.copytree(lib, os.path.join(ws, "lib"))

        for name in names:
            path = os.path.join(HERE, name)
            raw = open(path, "rb").read()
            src = raw.decode("utf-8", errors="replace")
            ungated_case = name not in gated
            verdict, rules = classify_static(name, src)
            rec = dict(name=name, ungated=ungated_case, verdict=verdict,
                       rules=[dict(rule=r, reason=t) for r, t in rules],
                       manual=False, notes=[], ops=sorted(missing_ops(src)))
            if ungated_case:
                # 无 golden → 不在门禁内。结论没有参照物,单列 MANUAL 桶,
                # **不要**把它混进 DECLARE 名单去喂合成器(§0.2:补 golden 前
                # 谁都跑不到它,按结论动手等于对着一个没人验证的输出改语料)。
                rec["verdict"] = "MANUAL"
                rec["manual"] = True
                rec["notes"].append("无 .expected:不在门禁内,分类只作参考,"
                                    "补 golden 前不要按结论动手")

            if args.probe and not ungated_case:
                exp_raw = norm(open(os.path.join(HERE, name[:-4] + ".expected"),
                                    encoding="utf-8", errors="replace").read())
                uo = any(m in src for m in UNORDERED_MARKERS)

                # ── 控制组:字节级原样复制 ──
                dst = os.path.join(ws, name)
                shutil.copyfile(path, dst)
                rc0, out0, err0 = run_eko(dst)
                e_cmp, g_cmp = compare(exp_raw, norm(out0), uo)
                ok0 = (rc0 == 0 and g_cmp == e_cmp)

                # ── arena 组:--gc=none ──
                rcN, _, errN = run_eko(dst, ("--gc=none",))

                # ── 追加组:末尾加一行 import "gc";(字节级追加,原字节不动) ──
                body = raw if raw.endswith(b"\n") else raw + b"\n"
                with open(dst, "wb") as fh:
                    fh.write(body + b'import "gc";\n')
                rcA, outA, errA = run_eko(dst)
                _, gA_cmp = compare(exp_raw, norm(outA), uo)
                okA = (rcA == 0 and gA_cmp == e_cmp)
                os.remove(dst)

                rec["probe"] = dict(control_rc=rc0, control_ok=ok0, arena_rc=rcN,
                                    append_rc=rcA, append_ok=okA,
                                    append_delta=(rcA != rc0 or okA != ok0),
                                    append_err=(errA.strip().splitlines()[0][:110]
                                                if errA.strip() else ""))
                if not ok0:
                    rc0r, msg = ("控制组 rc=%s,未能复现基线" % rc0), \
                        (err0.strip().splitlines()[0][:110] if err0.strip() else "")
                    rec["verdict"] = "NO-DECLARE"
                    rec["notes"].append(rc0r + (" | " + msg if msg else ""))
                    rec["rules"].append(dict(rule="R3", reason="控制组复现不了基线"
                                                + ((": " + msg) if msg else "")
                                                + " —— 基线本身有问题,先修基线再谈声明化"))
                if rcN != 0:
                    rec["verdict"] = "NO-DECLARE"
                    msg = errN.strip().splitlines()[0][:110] if errN.strip() else ""
                    rec["rules"].append(dict(rule="R4", reason=
                        "「断言依赖编译期错误」的可执行形态:--gc=none 下 rc=%s(%s)%s"
                        % (rcN, classify_diag(rcN, errN),
                           (" | " + msg) if msg else "")
                        + ";声明 GC 会覆盖 --gc=none(§0.4 第 4 行),"
                          "编译错误会静默变成通过"))
                if rec["probe"]["append_delta"]:
                    rec["verdict"] = "NO-DECLARE"
                    rec["rules"].append(dict(rule="R5", reason=
                        "末尾追加后状态相对控制组变化(rc %s→%s)%s"
                        % (rc0, rcA, (": " + rec["probe"]["append_err"])
                           if rec["probe"]["append_err"] else "")))

            elif args.probe and ungated_case:
                dst = os.path.join(ws, name)
                shutil.copyfile(path, dst)
                rc0, _, err0 = run_eko(dst)
                rcN, _, errN = run_eko(dst, ("--gc=none",))
                os.remove(dst)
                rec["probe"] = dict(control_rc=rc0, control_ok=None, arena_rc=rcN,
                                    append_rc=None, append_ok=None, append_delta=None,
                                    append_err="")
                if rc0 != 0:
                    rec["rules"].append(dict(rule="R4", reason=
                        "无 golden,且 rc=%s —— 这就是「断言依赖编译期错误」的真实形态(%s)"
                        % (rc0, classify_diag(rc0, err0))))
                    rec["notes"].append("判据 3 在门禁集上恒为 0 命中(结构性的:"
                                        "门禁用例必须 rc=0),真实命中都在这一桶")
            rows.append(rec)
    finally:
        if ws:
            shutil.rmtree(ws, ignore_errors=True)

    fp1 = sha256(EKO) if (args.probe and os.path.isfile(EKO)) else None
    sha_ok = (fp0 == fp1) if fp0 else None
    if sha_ok is False:
        print("!! 运行期间 ekoc 被换过(%s → %s),本轮结论横向不可比" % (fp0, fp1))
        return 3
    if args.baseline_sha and fp1 and fp1 != args.baseline_sha:
        print("!! 跑后 sha256 != 基线 %s,本轮结论作废" % args.baseline_sha)
        return 3

    # ── 输出 ──
    dec = [r for r in rows if r["verdict"] == "DECLARE"]
    nod = [r for r in rows if r["verdict"] == "NO-DECLARE"]
    man = [r for r in rows if r["manual"]]
    tally = {}
    for r in rows:
        for d in r["rules"]:
            tally[d["rule"]] = tally.get(d["rule"], 0) + 1

    if args.json:
        print(json.dumps(dict(measured_at=stamp, ekoc=EKO, ekoc_sha256=fp1,
                              probe=args.probe, gated=len(gated), ungated=len(ungated),
                              orphan_expected=orphan, rows=rows),
                         ensure_ascii=False, indent=1))
    else:
        print("=" * 78)
        print("GC 声明化分类器   测量时刻 %s" % stamp)
        print("=" * 78)
        print("口径    : test/*.eko 且有同名 .expected(与 run_all_expected.py:149-150 一致)")
        print("门禁用例 %d   无 golden %d   孤儿 .expected %d   本次分类 %d"
              % (len(gated), len(ungated), len(orphan), len(rows)))
        print("exe     : %s" % EKO)
        if fp1:
            print("sha256  : %s  (跑前=跑后: %s; 与基线一致: %s)"
                  % (fp1, "是" if sha_ok else "否",
                     "是" if (not args.baseline_sha or fp1 == args.baseline_sha) else "否"))
        print("keywords: 从 cwd=%s 经 %s 解析到(Lexer.hpp:817-823 自检通过)"
              % (ROOT, kw))
        print("探针    : %s" % ("控制组 + --gc=none + 末尾追加" if args.probe else "未开(纯静态)"))
        print()
        print("─ 结论汇总 " + "─" * 62)
        print("  声明 DECLARE      %3d" % len(dec))
        print("  不声明 NO-DECLARE  %3d" % len(nod))
        print("  需人工 MANUAL     %3d  (无 .expected,不在门禁内)" % len(man))
        if tally:
            print("  判据命中次数      %s" % "  ".join("%s=%d" % (k, tally[k])
                                                        for k in sorted(tally)))
        print()
        print("─ 逐用例 " + "─" * 66)
        for r in rows:
            tag = "MANUAL" if r["manual"] else r["verdict"]
            print("  %-34s %-12s %s" % (r["name"], tag,
                  " ".join("[" + d["rule"] + "]" for d in r["rules"])))
            for d in r["rules"]:
                print("        └ %s" % d["reason"])
            for n in r["notes"]:
                print("        · %s" % n)
            if r["ops"] and args.probe:
                print("        · 含兜底算符表没有的算符 %s(cwd 跑偏时会假失败)"
                      % "".join(r["ops"]))
        print()
        print("─ 不声明名单(可直接喂给 B4.1 的合成器) " + "─" * 30)
        print("  " + ", ".join(r["name"] for r in nod) if nod else "  (空)")
        print()
        print("─ 声明名单 " + "─" * 62)
        print("  " + ", ".join(r["name"] for r in dec) if dec else "  (空)")

    if args.strict and man:
        return 2
    return 0


# 加 __main__ 守卫,是为了让本模块能被别人 import 来复用判据函数
# (run_gc_matrix.py 若想把 R1/R2/R6 接过去,直接 import 即可,
#  不必把同一份判据抄成第二份 —— 抄一份就多一处会过期的副本)。
if __name__ == "__main__":
    sys.exit(main())