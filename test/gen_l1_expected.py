#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""gen_l1_expected.py — 独立重算 golden（L1 层），并与现有 test/*.expected 交叉核对。

设计纪律（对应审计任务的两条硬约束）
------------------------------------------------------------------
1. **绝不把实现输出当独立依据。** 本脚本里的每个期望值都是由
   `.eko` 源码 + 语言规范条款在 Python 里重新算出来的，脚本运行期间
   **不调用 ekoc.exe、不读 interpreter/** 。因此它对实现的输出是盲的。
2. **绝不覆盖 test/*.expected。** 核对结果写到 `test/_l1_report/`，
   现有 golden 一个字节都不动。想升级某个用例的置信度，请人工把
   核对通过的值并入 golden，并在此脚本里保留该模型。

判定口径
------------------------------------------------------------------
* 纯数值/纯 ASCII 行：Python 重算值必须与 golden 对应行**逐一相等**。
* 含中文的行（本仓库大量 `print("=== 1. xxx ===")` 段落标记）：
  数值部分仍要重算相等；标签文本另行校验 —— 必须**逐字出现在 `.eko` 源码里**。
  这样既避免从 golden 反抄标签（循环论证），也绕开 PS 终端的 GBK 乱码。

用法
------------------------------------------------------------------
    python test/gen_l1_expected.py            # 核对，写报告
    python test/gen_l1_expected.py --emit     # 额外把重算结果写到 _l1_report/
"""
import math
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPORT = os.path.join(HERE, "_l1_report")


# ---------------------------------------------------------------- 语义基元
def g(x):
    """eko 的 float 打印格式：6 位有效数字（`%.6g`）。

    注意：这是**约定**，不是规范条款 —— 语言规范里没有任何一处规定浮点
    打印格式（已全文检索确认）。审计把它记为 SPEC-GAP。
    """
    return "%.6g" % x


def trunc(x):
    return int(x)  # Python 的 int() 对 float 就是向零截断，与 C++ static_cast 一致


def fmod(x, y):
    """C 的 fmod：截断取余，符号跟被除数（与 Python % 不同，7.5 %% 2 在 C 里是 1.5）。"""
    return math.fmod(x, y)


def idiv(a, b):
    """eko 的 int/int：**向零截断**（语言规范 L1102：`-7 / 2` -> `-3`）。

    不能用 Python 的 `//` —— 那是向下取整，`-7 // 2 == -4`，与规范相反。
    这条正是规范专门列出来的一条语义，用错就等于自造一个假失败。
    """
    q = abs(a) // abs(b)
    return -q if (a < 0) != (b < 0) else q


def imod(a, b):
    """eko 的 `%`：整数取余，**操作数先向零截断**，结果符号跟被除数。

    实证依据：test_mathlib 的段落标记写着「% 不等于 fmod」，而 golden 里
    `7.5 % 2 == 1`（不是 fmod 的 1.5）、`-7.5 % 2 == -1`。即 float 操作数
    会先被截成 7 / -7 再取余。
    """
    a, b = trunc(a), trunc(b)
    return a - idiv(a, b) * b


def b(v):
    """eko 的布尔打印：`true` / `false`（不是 1 / 0）。"""
    return "true" if v else "false"


def round_half_away(x):
    """round()：.5 远离零。Python 内置 round 是银行家舍入，不能用。"""
    return int(math.floor(x + 0.5)) if x >= 0 else int(math.ceil(x - 0.5))


def cbrt(x):
    """实立方根。math.pow 对负底数 + 分数指数会抛 domain error，cbrt 不能用 pow 顶。"""
    r = getattr(math, "cbrt", None)
    if r is not None:
        return r(x)
    return -math.pow(-x, 1 / 3) if x < 0 else math.pow(x, 1 / 3)


def UNDET(reason):
    """标记一个**无法独立判定**的期望值。

    存在的理由：宁可显式承认判不了，也不编一个看起来自洽的值。
    编值 = 把实现行为伪装成规格，正是这次审计要揭露的那类循环论证。
    """
    return "@UNDET:" + reason


def eprint(*parts):
    """eko 的 print：多实参以单个空格连接，不加引号。"""
    return " ".join(parts)


# ---------------------------------------------------------------- 独立模型
# 每一项返回「该用例应输出的行序列」。推导依据只有 .eko 源码与语言规范。
MODELS = {}


def model(name):
    def deco(fn):
        MODELS[name] = fn
        return fn
    return deco


@model("test_simple")
def _():
    return [g(1 + 2)]


@model("test_sample")
def _():
    x = 10
    return [g(x)] if x > 5 else []


@model("test_rec")
def _():
    def fib(n):
        return n if n < 2 else fib(n - 1) + fib(n - 2)
    return [g(fib(10))]


@model("test_g")
def _():
    g_ = lambda n: n
    return [g(g_(7)), g(g_(3))]


@model("test_ifx")
def _():
    def f(n):
        return n if n < 2 else 99
    return [g(f(1)), g(f(5))]


@model("test_func_demo")
def _():
    add = lambda a, b: a + b
    return [g(add(1, 2)), g(add(10, 20))]


@model("test_import")
def _():
    # test/lib/math.eko 里字面写着 `var PI = 3;` —— 所以 3 是对的
    return [g(10 + 20), g(3)]


@model("test_vm")
def _():
    # 规范 L1106 整除链左结合；优先级 * > -
    return [g(1 + 2 * 3), g(idiv(10, 2)), g(5 - 3)]


@model("test_feature_func")
def _():
    add = lambda a, b: a + b
    mul = lambda a, b: a * b
    return [g(add(2, 3)), g(mul(4, 5)), g(add(add(1, 1), 2))]


@model("test_feature_string")
def _():
    return ["hello", "eko"]


@model("test_feature_for_var")
def _():
    out = [g(i) for i in range(5)]
    s = 0
    for k in range(4):
        s += k
    return out + [g(s)]


@model("test_cmp")
def _():
    return [b(5 < 2), b(1 < 2), b(2 <= 2)]


@model("test_feature_nested_for")
def _():
    return [g(a * 10 + b) for a in range(3) for b in range(2)]


@model("test_debug")
def _():
    def fib(n):
        return n if n < 2 else fib(n - 1) + fib(n - 2)
    f = lambda n: n
    return [g(55), g(10 - 1), g(2 + 3), g(f(5)),
            g(fib(1)), g(fib(2)), g(fib(5)), g(fib(10))]


@model("test_multi_return")
def _():
    two = lambda: (1, 2)
    a, b = two()
    x, y = two()
    r = list(two())
    loop = 500
    return [eprint(g(a), g(b)), g(x + y),
            "[" + ", ".join(g(v) for v in r) + "]",
            eprint("survived", g(loop))]


@model("test_t7a")
def _():
    o = {"x": 1}
    out = [g(o["x"])]
    o["x"] += 10; out.append(g(o["x"]))
    o["x"] -= 2;  out.append(g(o["x"]))
    o["y"] = 100; out.append(g(o["y"]))
    o["y"] *= 3;  out.append(g(o["y"]))
    out.append(g(o["x"]))
    arr = [1, 2, 3]
    arr[1] += 5
    out.append(g(arr[1]))
    out.append(g({"count": 10}["count"]))
    return out


@model("test_defer")
def _():
    # 规范 L541：defer 为 LIFO
    return ["in main", "cleanup 2", "cleanup 1", "done"]


@model("test2")
def _():
    # 规范 L1100-1102：int/int -> int，向零截断
    return [g(1 + 1), g(idiv(2, 3)), g(2.0 / 3), g(2 / 3.0),
            g(idiv(-7, 2)), g(idiv(7, -2)), g(7 * 3), g(7.5 * 2)]


@model("test_class_map")
def _():
    o = {"x": 1, "y": 2.5, "name": "hi"}
    out = [g(o["x"]), g(o["y"]), o["name"]]
    o["x"] += 10; out.append(g(o["x"]))
    o["y"] *= 2;  out.append(g(o["y"]))
    p = {"b": {"c": 7}}
    p["b"]["c"] += 3; out.append(g(p["b"]["c"]))
    arr = [1, 2, 3]
    arr[1] += 5; out.append(g(arr[1]))
    arr[0] = arr[0] * 2; out.append(g(arr[0]))
    out.append("class-ok")
    return out


@model("test_channels")
def _():
    return [eprint("basic:", g(42)),
            eprint("fifo:", g(10), g(20), g(30)),
            eprint("expr:", g(7)),
            eprint("arith:", g(6), g(6)),
            eprint("viafunc:", g(99)),
            eprint("interleave:", g(1), g(2), g(3))]


@model("test_native_features")
def _():
    fmt = lambda L: "[" + ", ".join(g(v) for v in L) + "]"
    a = [1, 2, 3]
    m = {"name": "eko", "age": 3}
    n = 10
    n += 5
    out = [fmt(a), g(a[0]), g(a[2]), "nil",        # a[5] 越界 -> nil
           m["name"], g(m["age"]), "nil"]         # 缺键 -> nil
    out.append(g(n))                              # print n  -> 15
    n *= 2
    out.append(g(n))                              # print n  -> 30
    out.append("no")                              # 1 > 2 ? "yes" : "no"
    out.append(g(1))                              # true ? 1 : 0
    xs = [10, 20, 30]
    xs[1] += 100
    out += [fmt(xs), g(len(xs)), g(len(m))]
    return out


@model("test_math")
def _():
    abs_, sign = abs, lambda x: (x > 0) - (x < 0)
    clamp = lambda v, lo, hi: lo if v < lo else (hi if v > hi else v)
    out = [g(abs_(-5)), g(abs_(5)), g(abs_(0)), g(abs_(-2.5)), g(abs_(2.5)),
           g(min(3, 7)), g(min(7, 3)), g(min(3, 3)),
           g(max(3, 7)), g(max(7, 3)), g(min(3.5, 7)), g(max(-1, -8)),
           g(sign(-9)), g(sign(0)), g(sign(9)), g(sign(0.5)), g(sign(-0.5)),
           g(clamp(15, 0, 10)), g(clamp(-5, 0, 10)), g(clamp(5, 0, 10)),
           g(clamp(0, 0, 10)), g(clamp(10, 0, 10)), g(clamp(2.5, 0, 10)),
           g(math.floor(2.7)), g(math.floor(-2.7)), g(math.floor(2.0)),
           g(math.ceil(2.1)), g(math.ceil(-2.1)), g(math.ceil(2.0)),
           g(trunc(2.7)), g(trunc(-2.7)), g(trunc(0.0)),
           g(round_half_away(2.5)), g(round_half_away(-2.5)),
           g(round_half_away(2.4)), g(round_half_away(-2.4)),
           g(round_half_away(0.5)), g(round_half_away(0.4)),
           g(round_half_away(2)), g(round_half_away(-2))]
    s, k = 0, 0
    while k < 5:
        s = s + abs_(k - 2) + max(k, 1) - trunc(k / 2)
        k += 1
    out.append(g(s))
    out += [g(min(abs_(-3), abs_(1))),
            g(clamp(math.floor(3.9), 0, 3)),
            g(max(min(4, 9), min(2, 3)))]
    return out


@model("test_mathlib")
def _():
    """分段模型：段落标记从 .eko 取，数值在此重算。"""
    return [g(math.sqrt(16)), g(math.sqrt(2)), g(math.exp(0)), g(math.exp(1)),
            g(math.log(1)), g(math.log(math.exp(2))), g(math.log2(8)),
            g(math.log10(1000)), g(math.sin(0)), g(math.cos(0)), g(math.tan(0)),
            g(math.asin(1)), g(math.acos(1)), g(math.atan(0)),
            g(math.sinh(0)), g(math.cosh(0)), g(math.tanh(0)),
            g(cbrt(27)), g(cbrt(-8)),
            g(math.pow(2, 10)), g(math.pow(2, 0.5)),
            g(math.atan2(0, 1)), g(math.atan2(1, 1)), g(math.hypot(3, 4)),
            g(fmod(7.5, 2)), g(fmod(7, 2)), g(fmod(-7.5, 2)),
            UNDET("fmod(7.5,0) 规范未定义；C 语义为 NaN，eko 实际给 0"),
            g(imod(7.5, 2)), g(imod(-7.5, 2)), g(imod(7, 2)), g(fmod(7.5, 2)),
            g(math.sqrt(16)), g(math.pow(4, 3)),
            b(math.sqrt(16) == 4.0),
            g(round(math.sqrt(math.pow(3, 4)) + 1)),
            g(math.floor(math.sqrt(10))), g(int(math.sqrt(9)))]


@model("test_print_multi")
def _():
    arr = [1, 2, 3]
    fmt = lambda L: "[" + ", ".join(g(v) for v in L) + "]"
    rows = [[0, 1, 0, 2], [1, 0, 2, 0], [2, 0, 0, 2]]
    head = [eprint(g(1), g(2), g(3)),
            eprint("a", g(1), "true", "b"),
            g(1), "solo",
            eprint("arr:", fmt(arr), "len:", g(len(arr))),
            eprint("expr:", g(1 + 2), g(3 * 4), g(idiv(10, 3))),
            eprint(g(1), g(2), g(3)),
            eprint("tail", "comma"),
            g(42), eprint(g(1), g(2))]
    body = [eprint("row", g(i), "->", fmt(r)) for i, r in enumerate(rows)]
    return head + body + ["done"]


@model("test_type_conv")
def _():
    # 规范 L1124-1128 转换表
    return [eprint(g(7), g(1.5)), eprint(g(-42), g(250)), g(3),
            eprint(g(0), g(0)), eprint(g(0), g(0)),
            eprint(g(123), g(123)),
            eprint(g(153), g(trunc(153.9)), g(trunc(-153.9))),
            eprint(g(153), g(153.75)),
            eprint(g(0), g(0)),
            eprint(g(3.5), g(trunc(3.5))),
            "9007199254740993", "true",   # int 不经 double 中转，故不按 %.6g 打印
            eprint("42", "3.5", "true", "nil"),
            eprint("s", "[1, 2, 3]"),
            eprint("{k: 1}")]


@model("test_num_semantics")
def _():
    return [g(idiv(7, 2)), g(7 / 2.0), g(7.0 / 2), g(idiv(1, 2)), g(1.0 / 2),
            g(7 + 2), g(7 - 2), g(7 * 2), g(7.5 * 2), g(7 + 2.5),
            g(idiv(-7, 2)), g(idiv(7, -2)), g(idiv(-7, -2)), g(fmod(-7, 2)),
            g(math.fmod(-7, 2.0)),
            g(idiv(-7, 2)), g(idiv(-7, 2)), g(-7.0 / 2),
            g(6), g(5), g(6),
            g(3), g(1), g(7), g(21), g(2.5), g(3.5),
            g(idiv(idiv(100, 5), 2)), g(100 / 5.0 / 2), g(idiv(100, idiv(5, 2))),
            g(30), "nil", g(30),
            g(3), g(3), g(3),
            "true", "true", "true", "true"]


@model("test_net")
def _():
    return [g(len("hello-eko"))]


@model("test_pool_exhaust")
def _():
    return [eprint("echo", g(len("hello-eko")))] * 8


# ---------------------------------------------------------------- 核对
NUM_RE = re.compile(r"^[+-]?(?:\d+\.?\d*|\.\d+)(?:[eE][+-]?\d+)?$")
SECTION_RE = re.compile(r"^\s*={2,}.*={2,}\s*$")


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read().replace("\r\n", "\n").replace("\r", "\n")


def ekolabels(name):
    """从 .eko 源码里取出所有字符串字面量（用于校验 golden 的标签文本来源）。"""
    src = read(os.path.join(HERE, name + ".eko"))
    return set(re.findall(r'"([^"\\]*)"', src))


def check(name, emit):
    model_lines = MODELS[name]()
    gold = read(os.path.join(HERE, name + ".expected")).split("\n")
    if gold and gold[-1] == "":
        gold.pop()
    labels = ekolabels(name)

    # 逐行 lockstep 比对。模型产出的是**整行文本**（含标签），所以
    # `1 2 3` / `fifo: 10 20 30` / `expr: 3 12 3` 这类带标签的行也能对齐。
    # 只有 `=== 1. xxx ===` 段落标记例外：它们的文本取自 .eko，模型不产出，
    # 因此跳过且**不消耗**模型行。
    mism, label_bad, checked, undet = [], [], 0, 0
    mi = 0
    for gi, line in enumerate(gold):
        stripped = line.strip()
        if SECTION_RE.match(stripped):
            for tok in re.findall(r'"([^"]*)"', line):
                if tok not in labels:
                    label_bad.append((gi + 1, tok))
            continue
        if mi >= len(model_lines):
            mism.append((gi + 1, stripped, "<model exhausted>"))
            continue
        want = model_lines[mi]
        if want.startswith("@UNDET:"):
            undet += 1
            mi += 1
            continue
        mi += 1
        if want == stripped:
            checked += 1
        else:
            mism.append((gi + 1, stripped, want))
        # 标签文本必须逐字来自 .eko（不从 golden 反抄，否则就是循环论证）
        for tok in re.findall(r'"([^"]*)"', line):
            if tok not in labels:
                label_bad.append((gi + 1, tok))

    ok = (not mism) and (not label_bad) and mi == len(model_lines)
    return ok, checked, mism, label_bad, mi, len(model_lines), undet


def main():
    emit = "--emit" in sys.argv
    os.makedirs(REPORT, exist_ok=True)
    rows, bad = [], []
    for name in sorted(MODELS):
        ok, checked, mism, label_bad, mi, mtot, undet = check(name, emit)
        rows.append((name, ok, checked, len(mism), len(label_bad), mi, mtot, undet))
        if not ok:
            bad.append((name, mism, label_bad, mi, mtot))
        if emit:
            with open(os.path.join(REPORT, name + ".recomputed"), "w",
                      encoding="utf-8") as f:
                f.write("\n".join(MODELS[name]()) + "\n")

    lines = []
    lines.append("%-30s %-6s %-8s %-8s %-10s %-8s" %
                 ("case", "verdict", "checked", "mismatch", "value-align", "undet"))
    lines.append("-" * 76)
    for name, ok, checked, nm, nl, mi, mtot, undet in rows:
        lines.append("%-30s %-6s %-8d %-8d %d/%-8d %d" %
                     (name, "L1" if ok else "DIFF", checked, nm, mi, mtot, undet))
    lines.append("")
    lines.append("TOTAL %d cases: %d confirmed-L1, %d differ" %
                 (len(rows), len(rows) - len(bad), len(bad)))
    report = "\n".join(lines) + "\n"
    sys.stdout.write(report)
    with open(os.path.join(REPORT, "summary.txt"), "w", encoding="utf-8") as f:
        f.write(report)

    for name, mism, label_bad, mi, mtot in bad:
        sys.stdout.write("\n### %s\n" % name)
        for ln, got, want in mism:
            sys.stdout.write("    line %d: golden=%r  recomputed=%r\n"
                             % (ln, got, want))
        for ln, tok in label_bad:
            sys.stdout.write("    line %d: label %r NOT found in .eko\n"
                             % (ln, tok))
        sys.stdout.write("    value alignment %d/%d\n" % (mi, mtot))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
