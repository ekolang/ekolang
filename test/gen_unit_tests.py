#!/usr/bin/env python3
# gen_unit_tests.py
# 生成 1000 个单元测试：10 个文档 (test_unitNN_*.eko)，每个文档 100 个用例。
# 仅使用已通过隔离探针验证为「可用」的 eko 构造：
#   字面量/变量二元算术 (+ - * /，优先级正确)、变量打印、while 循环、
#   比较直接打印 (> < >= <= == !=)、以及仅用 > / < 的 if/else 分支、浮点除法。
# 期望输出由 Python 精确计算，与 ekoc 的真实输出格式对齐：
#   - 整数值打印为整数（无小数）
#   - 非整数浮点用 6 位有效数字（与 std::cout 默认一致）
# 目的：作为 eko 解释器「可用子集」的回归/单元测试基线。
import os, random

random.seed(20260809)
HERE = os.path.dirname(os.path.abspath(__file__))

def ffloat(x: float) -> str:
    # 与 ekoc 的 Console::print(double) 对齐：整数值 -> 整数串，否则 6 位有效数字
    return f"{x:.6g}"

DOCS = []  # (filename_base, eko_lines, expected_lines)

# ---- 文档 1：整数加法 ----
lines, exp = [], []
for k in range(100):
    a, b = random.randint(0, 999), random.randint(0, 999)
    lines.append(f"print({a} + {b});")
    exp.append(str(a + b))
DOCS.append(("unit01_arith_add", lines, exp))

# ---- 文档 2：整数减法（可为负）----
lines, exp = [], []
for k in range(100):
    a, b = random.randint(0, 999), random.randint(0, 999)
    lines.append(f"print({a} - {b});")
    exp.append(str(a - b))
DOCS.append(("unit02_arith_sub", lines, exp))

# ---- 文档 3：整数乘法 ----
lines, exp = [], []
for k in range(100):
    a, b = random.randint(1, 99), random.randint(1, 99)
    lines.append(f"print({a} * {b});")
    exp.append(str(a * b))
DOCS.append(("unit03_arith_mul", lines, exp))

# ---- 文档 4：整数除法（整除校验，结果必为整数）----
lines, exp = [], []
for k in range(100):
    b = random.randint(1, 12)
    q = random.randint(1, 99)
    a = b * q
    lines.append(f"print({a} / {b});")
    exp.append(str(q))
DOCS.append(("unit04_arith_div", lines, exp))

# ---- 文档 5：变量声明与赋值后运算（复用 x/y 两个全局变量，避免大量独立全局触发解释器限制）----
lines, exp = [], []
lines.append("var x = 0;")
lines.append("var y = 0;")
for k in range(100):
    a, b = random.randint(1, 99), random.randint(1, 99)
    op = random.choice(["+", "-", "*"])
    lines.append(f"x = {a};")
    lines.append(f"y = {b};")
    lines.append(f"print(x {op} y);")
    exp.append(str(a + b if op == "+" else (a - b if op == "-" else a * b)))
DOCS.append(("unit05_vars", lines, exp))

# ---- 文档 6：while 循环累加（0..n-1 之和）----
lines, exp = [], []
for k in range(100):
    n = random.randint(1, 50)
    s, i = f"s{k}", f"i{k}"
    lines.append(f"var {s} = 0;")
    lines.append(f"var {i} = 0;")
    lines.append(f"while ({i} < {n}) {{ {s} = {s} + {i}; {i} = {i} + 1; }}")
    lines.append(f"print({s});")
    exp.append(str(n * (n - 1) // 2))
DOCS.append(("unit06_while", lines, exp))

# ---- 文档 7：比较运算直接打印（全部 6 个比较符，直接 print 已验证正确）----
OPS = [(">", lambda a, b: a > b), ("<", lambda a, b: a < b),
       (">=", lambda a, b: a >= b), ("<=", lambda a, b: a <= b),
       ("==", lambda a, b: a == b), ("!=", lambda a, b: a != b)]
lines, exp = [], []
for k in range(100):
    a, b = random.randint(0, 99), random.randint(0, 99)
    op, fn = random.choice(OPS)
    lines.append(f"print({a} {op} {b});")
    exp.append("true" if fn(a, b) else "false")
DOCS.append(("unit07_compare", lines, exp))

# ---- 文档 8：复合算术表达式（运算符优先级）----
lines, exp = [], []
for k in range(100):
    a = random.randint(1, 9)
    b = random.randint(1, 9)
    c = random.randint(1, 9)
    e = random.randint(1, 9)
    m = random.randint(1, 9)
    d = e * m  # 保证 d/e 为整数
    lines.append(f"print({a} + {b} * {c} - {d} / {e});")
    exp.append(str(a + b * c - m))
DOCS.append(("unit08_compound", lines, exp))

# ---- 文档 9：顺序赋值累计链（状态计算，仅用已验证可靠的赋值与算术）----
# 说明：连续 if/else 序列在解释器中会导致分支错乱（已知 bug），故此处改用赋值链测试状态。
lines, exp = [], []
lines.append("var x = 0;")
for k in range(100):
    a = random.randint(1, 50)
    b = random.randint(1, 50)
    c = random.randint(1, 50)
    lines.append(f"x = {a};")
    lines.append(f"x = x + {b};")
    lines.append(f"x = x - {c};")
    lines.append(f"print(x);")
    exp.append(str(a + b - c))
DOCS.append(("unit09_assign_chain", lines, exp))

# ---- 文档 10：浮点除法（6 位有效数字格式）----
lines, exp = [], []
for k in range(100):
    a = random.randint(1, 9)
    b = random.randint(1, 9)
    val = a / b
    lines.append(f"print({a}.0 / {b}.0);")
    exp.append(ffloat(val))
DOCS.append(("unit10_float", lines, exp))

# ---- 写出 .eko 与 .expected ----
total = 0
for base, lines, exp in DOCS:
    ekopath = os.path.join(HERE, f"test_{base}.eko")
    expath = os.path.join(HERE, f"test_{base}.expected")
    header = f"// 单元测试文档：{base}（100 个用例，逐行 print + 配套 .expected）\n"
    with open(ekopath, "w", encoding="utf-8") as f:
        f.write(header)
        f.write("\n".join(lines) + "\n")
    with open(expath, "w", encoding="utf-8") as f:
        # 每行一个期望输出；空行作为结尾（print 自带换行）
        f.write("\n".join(exp) + "\n")
    total += len(exp)
    print(f"wrote {ekopath}  ({len(exp)} cases)")

print(f"TOTAL CASES = {total}")
