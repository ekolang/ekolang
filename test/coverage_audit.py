"""审计 test/*.eko 的语法覆盖率。

用途：在补测试前，先知道哪些语法**一个测试都没覆盖**。
之前 `return a, b` 堆损坏能长期存在，就是因为它在 test/ 下零覆盖。
"""
import re
import sys
import glob
import os

# (语法名, 正则)。顺序即报告顺序。
SYNTAX = [
    ("chan 发送",        r"ch\s*<-\s*"),
    ("chan 接收",        r"<-\s*ch"),
    ("make(chan, N)",   r"make\(\s*chan\s"),
    ("for range",       r":=\s*range\b"),
    ("复合赋值",         r"[+\-*/]=(?!=)"),
    ("三元",            r"\?"),
    ("多返回值 return",  r"return\s+[^}\n,]+,"),
    ("break",           r"\bbreak\b"),
    ("continue",        r"\bcontinue\b"),
    ("switch",          r"\bswitch\b"),
    ("嵌套 func",        r"(?m)^\s{2,}func\s+\w+"),
    ("切片字面量",       r"\[\s*\d+\s*,"),
    ("map 字面量",       r'\{\s*"'),
    ("import",          r"(?m)^import\b"),
    ("自增自减",         r"\+\+|(?<!\w)--"),
    ("print 多实参",     r"print\([^)]*,"),
    ("短声明 :=",       r":="),
    ("struct",          r"\bstruct\b"),
    ("class",           r"\bclass\b"),
    ("interface",       r"\binterface\b"),
    ("defer",           r"\bdefer\b"),
    ("go",              r"(?m)^\s*go\s"),
    ("panic",           r"\bpanic\b"),
    ("string()",        r"\bstring\("),
    ("float64()",       r"\bfloat64\("),
    ("append",          r"\bappend\("),
    ("delete",          r"\bdelete\("),
    ("cap",             r"\bcap\("),
    ("has",             r"\bhas\("),
    ("for 三段",         r"for\s+\w+\s*:=.*;.*;"),
    ("while",           r"\bwhile\b"),
]


def main():
    files = sorted(glob.glob(os.path.join("test", "test_*.eko")))
    if not files:
        print("no test_*.eko found", file=sys.stderr)
        return 1

    rows = []
    for name, pat in SYNTAX:
        rx = re.compile(pat)
        hits = []
        for f in files:
            try:
                src = open(f, encoding="utf-8").read()
            except UnicodeDecodeError:
                continue
            # 去掉整行注释，避免「注释里提到语法」被算成覆盖
            code = "\n".join(
                ln for ln in src.splitlines() if not ln.lstrip().startswith("//")
            )
            if rx.search(code):
                hits.append(os.path.basename(f))
        rows.append((name, len(hits), hits))

    width = max(len(r[0]) for r in rows)
    uncovered = 0
    for name, n, hits in rows:
        mark = "OK " if n else "!! "
        if not n:
            uncovered += 1
        shown = ", ".join(hits[:3]) + (f" (+{len(hits)-3})" if len(hits) > 3 else "")
        print(f"{mark}{name:<{width}}  {n:>3}  {shown}")

    print()
    print(f"total syntax probed : {len(rows)}")
    print(f"uncovered          : {uncovered}")
    print(f"files scanned      : {len(files)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
