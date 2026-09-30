"""从生成的 .gen.cpp 里截取某段（函数定义等），用于诊断 native 代码生成。

单独放一个 .py 是因为 PowerShell 内联 python -c 遇到 { } 会被解析器吃掉，
每次都得改写重试，不如固化。

用法: python test/show_gen.py <gen.cpp 路径> <要截取的标识符> [前后各取几行]
"""
import io
import sys

def main() -> int:
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    path, needle = sys.argv[1], sys.argv[2]
    span = int(sys.argv[3]) if len(sys.argv) > 3 else 0
    src = io.open(path, encoding="utf-8", errors="replace").read()
    i = src.find(needle)
    if i < 0:
        print("未找到 %r 于 %s" % (needle, path))
        # 列出所有顶层定义名，方便排查是不是名字改了
        names = []
        for line in src.split("\n"):
            s = line.strip()
            if s.startswith("EkoValue ") and "(" in s:
                names.append(s.split("(")[0].replace("EkoValue ", ""))
        print("文件里出现的定义: " + ", ".join(names))
        return 1
    start = src.rfind("\n", 0, i) + 1
    # 往后取到配对的右花括号
    depth = 0
    j = start
    started = False
    while j < len(src):
        if src[j] == "{":
            depth += 1
            started = True
        elif src[j] == "}":
            depth -= 1
            if started and depth == 0:
                j += 1
                break
        j += 1
    if span:
        lo = src.rfind("\n", 0, max(0, start - 1))
        for _ in range(span):
            lo = src.rfind("\n", 0, lo) + 1
        start = lo
    print(src[start:j])
    return 0

if __name__ == "__main__":
    sys.exit(main())
