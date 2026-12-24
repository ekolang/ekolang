#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""docs/ 里的 eko 代码示例的文档测试（doctest，缺陷 L18）。

用法：

    python tools\\doctest.py docs\\语言技术文档.md        单个文档
    python tools\\doctest.py docs\\                       整个目录（递归 *.md）
    python tools\\doctest.py a.md b.md docs\\tech\\       混着给也行

═══════════════════════════════════════════════════════════════════════
§ 代码块约定（本文件是这个约定的单一事实来源）
═══════════════════════════════════════════════════════════════════════

只有 ``` 围栏且语言标签是 **eko** 的代码块才被考虑，例如：

    ```eko
    print(1 + 2)      // => 3
    var a = 7
    var b = 8
    print(a * b)      // => 56
    ```

规则（逐条都是刻意的，改之前先想清楚）：

  1. **期望输出由 `// =>` 注释给出。** 每个块里所有行中出现的
     `// => <文本>`，按出现顺序拼起来，就是这个块的**完整**期望 stdout。
     既可以跟在语句后面（`print(1 + 2)  // => 3`），也可以独占一行
     （放在块尾，描述整个块的输出），两种写法等价——反正都是注释，
     不影响语义。

  2. **块里一个 `// =>` 都没有 → SKIP，不跑。** 文档里大量代码块是
     「错误示例」「伪代码」「C++ 片段」，本来就跑不了。没写期望的块
     不是失败，是不参与——但会在汇总里单独计数，免得「跑了 0 个块、
     全绿」被误读成「文档都是对的」。

  3. **比对是逐行、去行尾空白、忽略末尾空行的**（CRLF/LF 等价）。
     不做子串匹配、不排序——除非块里写了 `// diff: unordered`
     （与 test/run_all_expected.py 的 UNORDERED_MARKERS 同一套标记），
     那时按「行的集合」比。并发（go）的打印顺序天生不确定，
     要求逐行一致等于要求「并发 = 确定性」。

  4. **只比 stdout。** stderr 里是错误信息，文档示例一般不演示错误
     输出（要演示错误的块请不要加 `// =>`，它会被 SKIP）。
     但 **rc != 0 一律 FAIL**——示例程序自己崩了，输出对不对已经没意义。

  5. `// =>` 后面的文本取**到行尾**为止，两端去空白。空文本
     （`// =>`）表示期望这一行是空串——通常你想要的是 `// => 0` 之类，
     纯空的期望写出来之前先想想是不是笔误（但工具不替你猜）。

═══════════════════════════════════════════════════════════════════════
§ cwd 是硬约束，不是习惯
═══════════════════════════════════════════════════════════════════════

与 test/run_all_expected.py 同一条坑：Lexer::config() 用**相对路径**
探测 keywords.json（"keywords.json", "../keywords.json", …），
cwd 不在 ekolang/ 里面时 `+=` 等操作符会被误报成「全角标点」。
所以本文件把子进程 cwd **写死成仓库根**，临时 .eko 也用绝对路径传。

═══════════════════════════════════════════════════════════════════════
§ 没有 ekoc.exe 时
═══════════════════════════════════════════════════════════════════════

exit 2，提示先跑 .\\build.bat（默认产物就是 interpreter\\ekoc.exe）。
EKO_BIN 环境变量可覆盖 exe 路径（共享产物被别的线占着时换个副本用），
与 run_all_expected.py 的约定一致。
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))
EKO = os.environ.get("EKO_BIN") or os.path.join(ROOT, "interpreter", "ekoc.exe")

TIMEOUT = 10  # 单个块的超时。文档示例都该是毫秒级跑完的。

# 与 run_all_expected.py:286 同一套标记（那边是源文件里的注释，这边是
# Markdown 代码块里的注释，形式相同：`// diff: unordered`）。
UNORDERED_MARKERS = ("diff: unordered", "输出顺序无关")

# `// => 期望文本` 的提取。=> 两侧允许空白；文本取到行尾。
EXPECT_RE = re.compile(r"//\s*=>\s*(.*?)\s*$")

# 围栏起始行。三个及以上反引号都收（文档里嵌套示例会用 ````）。
#
# 语言标签只允许 [A-Za-z0-9_+.-]：实测 docs\语言技术文档.md 里有正文行
# 以 ``` 开头、后面跟着 `.native.exe`）而单独跑… 这种中文散文
# （标签里带反引号和全角括号）。若标签用 \S* 会把它误认成围栏起点，
# 然后向下找闭合围栏、吞掉中间所有真实内容。收紧标签字符集后，
# 这类行整个匹配失败（）等字符不在集合里），自然跳过。
FENCE_RE = re.compile(r"^(`{3,})\s*([A-Za-z0-9_+.\-]*)\s*$")


def norm_lines(s):
    """比对前的规范化：CRLF→LF、去行尾空白、去末尾空行。

    为什么不是更严的逐字节比：文档里的期望是人写的注释，行尾有没有
    空格不该决定成败。为什么不是更松的去所有空白：那会把
    `print(1, 2)` 与 `print(1,2)` 的输出差异也吃掉。
    """
    lines = [ln.rstrip() for ln in s.replace("\r\n", "\n").replace("\r", "\n").split("\n")]
    while lines and lines[-1] == "":
        lines.pop()
    return lines


def extract_blocks(md_text):
    """从 Markdown 里抽出 ```eko 代码块。

    返回 [(起始行号, 块文本), ...]。行号是围栏 ``` 那一行的 1-based
    行号——报错时要能直接跳到文档那一行。
    """
    blocks = []
    lines = md_text.split("\n")
    i = 0
    while i < len(lines):
        m = FENCE_RE.match(lines[i])
        if not m:
            i += 1
            continue
        fence, tag = m.group(1), m.group(2)
        # 找同长度或更长的闭合围栏（CommonMark 规则：```` 不能被 ``` 闭合）
        j = i + 1
        close = None
        while j < len(lines):
            m2 = FENCE_RE.match(lines[j])
            if m2 and len(m2.group(1)) >= len(fence) and not m2.group(2):
                close = j
                break
            j += 1
        if close is None:
            # 未闭合的围栏：不把它当围栏，从下一行继续扫。
            # （用 break 会让一个多余的 ``` 把文档剩下的内容全吞掉。）
            i += 1
            continue
        if tag == "eko":
            body = "\n".join(lines[i + 1:close])
            blocks.append((i + 1, body))
        i = close + 1
    return blocks


def parse_expectations(block_text):
    """收集块内所有 `// => ...`，返回 (期望行列表, 是否 unordered)。

    期望 = 按出现顺序排列的 `// =>` 文本。unordered 标记与
    run_all_expected.py 的源文件标记同名同形，只是写在块里。
    """
    expected = []
    unordered = False
    for ln in block_text.split("\n"):
        if any(mk in ln for mk in UNORDERED_MARKERS):
            unordered = True
        m = EXPECT_RE.search(ln)
        if m:
            expected.append(m.group(1).rstrip())
    return expected, unordered


def run_block(block_text, tmpdir, seq):
    """把块写进临时 .eko，用 ekoc.exe 跑，返回 (rc, stdout文本)。"""
    path = os.path.join(tmpdir, "doctest_%03d.eko" % seq)
    # utf-8 无 BOM：实测带 BOM 时 Lexer 把第一行认成 '﻿print' 未声明。
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(block_text)
        if not block_text.endswith("\n"):
            f.write("\n")
    r = subprocess.run([EKO, "--no-cache", path], capture_output=True,
                       cwd=ROOT, timeout=TIMEOUT)
    return r.returncode, r.stdout.decode("utf-8", "replace")


def expand_paths(args):
    """把命令行参数展开成 .md 文件列表（目录递归）。"""
    files = []
    for p in args:
        if os.path.isdir(p):
            for dp, dns, fns in os.walk(p):
                dns[:] = [d for d in dns if not d.startswith(".") and d != "__pycache__"]
                for fn in sorted(fns):
                    if fn.endswith(".md"):
                        files.append(os.path.join(dp, fn))
        elif os.path.isfile(p):
            files.append(p)
        else:
            print("WARN: 跳过不存在的路径: %s" % p, file=sys.stderr)
    # 去重保序
    seen, out = set(), []
    for f in files:
        k = os.path.normcase(os.path.abspath(f))
        if k not in seen:
            seen.add(k)
            out.append(f)
    return out


def main():
    ap = argparse.ArgumentParser(
        description="扫描 Markdown 文档里的 ```eko 代码块，"
                    "按 `// => 期望输出` 注释验证实际输出（缺陷 L18）。")
    ap.add_argument("paths", nargs="+", help=".md 文件或目录（目录递归）")
    ap.add_argument("--list", action="store_true",
                    help="只列出块和期望，不真跑（检查约定写对没有）")
    args = ap.parse_args()

    if not os.path.exists(EKO):
        print("", file=sys.stderr)
        print("=" * 72, file=sys.stderr)
        print("ekoc.exe 不存在: %s" % EKO, file=sys.stderr)
        print("  先在仓库根跑 .\\build.bat（默认产物就是 interpreter\\ekoc.exe），", file=sys.stderr)
        print("  或设 EKO_BIN 指向一个已有的 exe。", file=sys.stderr)
        print("=" * 72, file=sys.stderr)
        return 2

    files = expand_paths(args.paths)
    if not files:
        print("没有找到任何 .md 文件", file=sys.stderr)
        return 2

    npass = nfail = nskip = 0
    failures = []

    tmpdir = tempfile.mkdtemp(prefix="eko-doctest-")
    seq = 0
    try:
        for md in files:
            try:
                text = open(md, encoding="utf-8", errors="replace").read()
            except OSError as e:
                print("WARN: 读不了 %s: %s" % (md, e), file=sys.stderr)
                continue
            blocks = extract_blocks(text)
            if not blocks:
                continue
            rel = os.path.relpath(md, ROOT)
            print("── %s" % rel)
            for start_line, body in blocks:
                expected, unordered = parse_expectations(body)
                loc = "%s:%d" % (rel, start_line)
                if not expected:
                    nskip += 1
                    print("   SKIP %s  （块里没有 // => 期望，不参与验证）" % loc)
                    continue
                if args.list:
                    print("   BLOCK %s" % loc)
                    for e in expected:
                        print("        期望行: %r" % e)
                    continue
                seq += 1
                try:
                    rc, out = run_block(body, tmpdir, seq)
                except subprocess.TimeoutExpired:
                    nfail += 1
                    failures.append((loc, ["<无>（没跑完就超时了）"],
                                     ["<超时 %ds 未退出，stdout 未取到>" % TIMEOUT],
                                     "TIMEOUT"))
                    print("   FAIL %s  （超时 %ds）" % (loc, TIMEOUT))
                    continue
                got = norm_lines(out)
                exp = norm_lines("\n".join(expected))
                if unordered:
                    got_c, exp_c = sorted(got), sorted(exp)
                else:
                    got_c, exp_c = got, exp
                if rc == 0 and got_c == exp_c:
                    npass += 1
                    print("   PASS %s" % loc)
                else:
                    nfail += 1
                    failures.append((loc, exp_c, got_c, rc))
                    print("   FAIL %s  rc=%s" % (loc, rc))
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)

    if args.list:
        print()
        print("（--list：只解析不运行）")
        return 0

    print()
    if failures:
        print("── 失败详情（实际 vs 期望）────────────────────────────────────")
        for loc, exp, got, rc in failures:
            print("  %s  rc=%s" % (loc, rc))
            print("    期望 stdout (%d 行):" % len(exp))
            for ln in exp:
                print("      %s" % ln)
            print("    实际 stdout (%d 行):" % len(got))
            for ln in got:
                print("      %s" % ln)
            print()
    print("==== doctest: %d blocks (%d with // => 期望), %d passed, %d failed, %d skipped（无 // => 期望）===="
          % (npass + nfail + nskip, npass + nfail, npass, nfail, nskip))
    if nskip and not (npass + nfail):
        print("注意：%d 个 eko 块全部没有 // => 期望标记——「0 失败」不等于「文档是对的」，"
              "只是这些块没被验证。" % nskip)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
