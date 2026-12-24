#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""verify_type_ann.py — 类型标注检查（零误报口径）。

覆盖范围（2026-11-04）：
  1. `var x <类型> = <字面量>`        标注与字面量类型不同 → 报错
  2. `var x <类型> = <已知返回类型的调用>`（用户函数 / int() 等转换）→ 报错
  3. `func f(...) <返回类型> { return <字面量> }`      返回类型不符 → 报错
  4. `func f(<类型>)` + 调用点传**孤立字面量**          实参类型不符 → 报错

不检查（动态类型下会误报）：变量、任意表达式、非孤立字面量。
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
EKOC = Path(os.environ.get("EKO_BIN") or (ROOT / "interpreter" / "ekoc.exe"))

CASES = [
    # ── var 标注 + 字面量 ──
    ('var x int = "s"', "类型不匹配"),
    ('var x int = 1.5', "类型不匹配"),
    ('var x float64 = 1', "类型不匹配"),
    ('var x string = 1', "类型不匹配"),
    ('var x bool = 1', "类型不匹配"),
    # ── 合法：标注与字面量一致（含 int8 这类宽度后缀）──
    ('var x int = 1\nprint(x)\n', None),
    ('var x int8 = 1\nprint(x)\n', None),
    ('var x string = "a"\nprint(x)\n', None),
    ('var x bool = true\nprint(x)\n', None),
    ('var x = "s"\nprint(x)\n', None),
    # ── 非字面量初始值：只认「已知返回类型的调用」──
    ('func f() int {\n    return 1\n}\nvar s int = f()\nprint(s)\n', None),
    ('func f() int {\n    return 1\n}\nvar s string = f()\nprint(s)\n',
     "类型不匹配"),
    ('var s string = int(1)\nprint(s)\n', "类型不匹配"),
    ('var s string = string(1)\nprint(s)\n', None),
    # ── 形参标注 + 返回类型 ──
    ('func f(a int, b string) int {\n    return a\n}\nprint(f(1, "x"))\n', None),
    ('func f() int {\n    return "s"\n}\nprint(f())\n', "返回值类型不匹配"),
    ('func f(a int) {\n    print(a)\n}\nf("s")\n', "实参类型不匹配"),
    ('func f(a int) {\n    print(a)\n}\nprint(f("s"))\n', "实参类型不匹配"),
    # 变量实参：类型可能在运行期被改，不猜（零误报）
    ('func f(a int) {\n    print(a)\n}\nx := 5\nf(x)\n', None),
    # 匿名函数同样支持标注
    ('var g = func(a int) int {\n    return a\n}\nprint(g(3))\n', None),
    # ── 赋值：只查「有显式标注的变量 + 孤立字面量」──
    ('var x int = 1\nx = 2\nprint(x)\n', None),
    ('var x int = 1\nx = "s"\nprint(x)\n', "赋值类型不匹配"),
    ('var x = 1\nx = "s"\nprint(x)\n', None),           # 没标注 → 动态
    ('func f(a int) {\n    a = "s"\n}\nf(1)\n', "赋值类型不匹配"),
    # ── struct 字段：只有实例类型已知时才查 ──
    ('struct P {\n    x int\n    y string\n}\n'
     'p := P()\np.x = 5\np.y = "s"\nprint(p.x, p.y)\n', None),
    ('struct P {\n    x int\n}\np := P()\np.x = "s"\nprint(p.x)\n',
     "赋值类型不匹配"),
    ('struct Q { int a, string b }\nq := new(Q)\nq.b = 2\nprint(q)\n',
     "赋值类型不匹配"),
    # ── 容器：只查 append 的第 1 个实参（其余内建的降级行为是钉死的语义）──
    ('print(append("s", 1))\n', "实参类型不匹配"),
    ('a := [1]\nprint(append(a, 2))\n', None),
    ('print(append(nil, 1))\n', None),                  # Go 风格：向 nil 追加
    ('print(len(5))\n', None),                          # 降级返回 0，不是错误
    ('print(cap("xy"))\n', None),                       # 同上
    ('print(has("abc", "a"))\n', None),
    ('print(delete("abc", 0))\n', None),
    # ── 容器标注 []T / [N]T / map[K]V ──
    ('var a []int = [1, 2, 3]\nprint(a)\n', None),
    ('var a [3]int = [1, 2, 3]\nprint(a)\n', None),
    ('var a []int = [1, "s"]\nprint(a)\n', "数组元素类型不匹配"),
    ('func f(a []int) {\n    print(a)\n}\nf([1, 2])\n', None),
    ('var m map[string]int = {"a": 1}\nprint(m)\n', None),
    ('var m map[string]int = {"a": "x"}\nprint(m)\n', "map 值类型不匹配"),
    ('var m map[string]int = {2: 1}\nprint(m)\n', "map 键类型不匹配"),
    ('var a []int = [1]\na = [2, "x"]\nprint(a)\n', "数组元素类型不匹配"),
    ('a := [1, "s"]\nprint(a)\n', None),      # 无标注 → 动态容器，不查
    # ── 变量到变量 / 字段读（只在源变量「全文件赋值一致」时才认）──
    ('a := 1\nvar b int = a\nprint(b)\n', None),
    ('a := 1\nvar b string = a\nprint(b)\n', "类型不匹配"),
    ('a := 1\na = "s"\nvar b string = a\nprint(b)\n', None),   # 源变量不稳定 → 不猜
    ('a := 1\nvar b int = 0\nb = a\nprint(b)\n', None),
    ('a := 1\nvar b string = "x"\nb = a\nprint(b)\n', "赋值类型不匹配"),
    ('struct P {\n    x int\n}\np := P()\np.x = 3\nvar b int = p.x\nprint(b)\n', None),
    ('struct P {\n    x int\n}\np := P()\np.x = 3\nvar b string = p.x\nprint(b)\n',
     "类型不匹配"),
    ('struct P {\n    x string\n}\np := P()\np.x = "s"\nvar b int = 0\nb = p.x\nprint(b)\n',
     "赋值类型不匹配"),
    ('func f(x) {\n    var b int = x\n    print(b)\n}\nf(1)\n', None),  # 形参未知 → 不猜
]


def run(cmd):
    return subprocess.run(cmd, capture_output=True, text=True,
                          encoding="utf-8", errors="replace")


def main():
    if not EKOC.exists():
        print(f"缺少 {EKOC}，先跑 build.bat", file=sys.stderr)
        return 1
    failed = 0
    with tempfile.TemporaryDirectory(prefix="eko-typeann-") as tmp:
        tmp = Path(tmp)
        for i, (src, want) in enumerate(CASES):
            p = tmp / f"c{i}.eko"
            p.write_text(src, encoding="utf-8")
            r = run([str(EKOC), str(p), "--target=vm", "--no-cache"])
            if want is None:
                ok = r.returncode == 0
                tag = "ok-case"
            else:
                ok = r.returncode != 0 and want in r.stderr
                tag = "mismatch"
            print(f"[{'PASS' if ok else 'FAIL'}] {tag} #{i}: rc={r.returncode}")
            if not ok:
                failed += 1
                print(f"  src: {src!r}")
                print(f"  stderr: {r.stderr.splitlines()[:1]}")
    print(f"==== {len(CASES)} cases: {len(CASES) - failed} passed / {failed} failed ====")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
