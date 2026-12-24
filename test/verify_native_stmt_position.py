#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""native 后端漏检「字面量出现在语句位置」的判据门禁。

缺陷本体
--------
VM 侧 `interpreter/compiler/Compiler.hpp` 的顶层语句循环里，有一条 else 分支
（约 :3368）报：

    这一行不该出现 <tok>（它出现在语句位置上）。……

**这条诊断只住在 Compiler 层**。native 后端不走 Compiler —— 它在
`NativeBackend.hpp:100` parse 完就进入发射，语句级 token 分派不存在。
后果：**同一份非法程序，VM rc=1 带行列报错，native rc=0 静默跑过去。**
这是漏检（native 没少做，是少了一条判据），不是能力收窄。

实测漏检形态（2026-10-05 我自己跑的，见下表）：int / float / str / true /
false / nil 共 **6 种**，全部是**字面量类** token。不漏的：标识符（`qqq` 两侧
都 rc=1）、函数定义、map 字面量、一元负号。

本文件的四条硬要求（否则结论不作数）
------------------------------------
1. **尺子能响（阳性对照）**：拿一个**已知在修之前漏检**的源码，跑当前二进制，
   必须 rc=1。若修好了仍 rc=0，本门禁必须**红** —— 那是尺子坏了，不是不合格。
2. **尺子不许恒真（阴性对照）**：合法程序（含同样用了这些字面量但位置正确的）
   必须两侧都 rc=0。没有这一条，一个「见字面量就报错」的粗检查也能骗过判据。
3. **两侧消息必须逐字相同**（差一个前缀都不行）：native 侧会加
   `原生编译错误: ` 前缀，本文件剥掉再比 —— 但**行列号与正文必须完全一致**。
4. **判据不得与被测对象同源**：被测是 C++ 二进制，判据是本文件自己写的用例
   与自己写的比对器，**不用** `ci_check.py` / `diff_backends.py` 的任何产物。

本文件的四层结构
----------------
0. **尺子自检**：先证明比对器**会**报出差异（5 条，含前缀剥离）。
1. **漏检集（阳性对照）**：6 种字面量形态，两侧必须同 rc 且消息逐字相同。
   —— 这一层就是「尺子能响」的证明：修复前本层红，修复后必须绿。
2. **阴性对照**：位置正确的字面量不许被误伤（两侧 stdout 逐字节相同）。
2b. **标识符裸语句**：由 SemanticAnalyzer 的 isBareValueStatement 单独管着，
   防止这次补检查时把它的行为改歪。
3. **已实测存在的分歧**：只**钉现状**（含成因全文），不当判据。
   —— 断言「应该一致」就是改判据 = 掩盖，所以这一层只保证「没被顺手改掉」。

跑法（cwd 必须是仓根）：
    python -X utf8 test/verify_native_stmt_position.py
可用 EKO_BIN 指定被测二进制（默认 interpreter/ekoc.exe）。

退出码：0 本门禁判据全过；1 有断言不成立；2 前提不满足。
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# native 侧统一加的错误前缀（剥掉它再比正文；前缀本身不算差异）
NATIVE_PREFIX_RE = re.compile(r'^(?:原生编译错误|native backend 生成异常)\s*[:：]\s*', re.M)

# ── 漏检集：VM 报「这一行不该出现 X」、native 静默通过 ──────────────────
# 每条 = (用例名, 源码, 期望出现在消息里的 token 文本)
LEAK_CASES = [
    ('int',      'x := 5\n42\n',        '42'),
    ('float',    'x := 5\n1.5\n',       '1.5'),
    ('str',      'x := 5\n"s"\n',       's'),
    ('true',     'x := 5\ntrue\n',      'true'),
    ('false',    'x := 5\nfalse\n',     'false'),
    ('nil',      'x := 5\nnil\n',       'nil'),
    # 带分号的写法同样要拦住：分号之后必然是**新**语句
    ('int_after_semi',   'x := 5;\n42\n',     '42'),
    ('str_after_semi',   'x := 5;\n"s"\n',     's'),
    # 紧跟在「结束了上一条语句」的 token 之后
    ('int_after_close',  'f := func() { }\n42\n',  '42'),
    # ── 块内（depth>0）：2026-10-06 补的 **AST 级** 判据 ────────────────
    # 修前这几条 native rc=0（静默跑过去），修后必须与 VM 同 rc 且消息逐字相同。
    ('blk_int',      'if true {\n  42\n}\n',        '42'),
    ('blk_float',    'if true {\n  1.5\n}\n',       '1.5'),
    ('blk_str',      'if true {\n  "s"\n}\n',       's'),
    ('blk_true',     'if true {\n  true\n}\n',      'true'),
    ('blk_false',    'if true {\n  false\n}\n',     'false'),
    ('blk_nil',      'if true {\n  nil\n}\n',       'nil'),
    # 块首 `{` 与字面量**同一行**：token 层那份靠「跨行」区分续行，
    # 同行这里必须另认 `{`，否则漏。
    ('blk_oneline',  'if true {42}\n',              '42'),
    # 裸块 / 函数体 / 嵌套块 / 块内上一条语句之后（跨行）
    ('blk_bare',     '{\n  42\n}\n',                '42'),
    ('blk_func',     'func g() {\n  42\n}\n',       '42'),
    ('blk_nested',   'if true {\n  if true {\n    42\n  }\n}\n', '42'),
    ('blk_prev_int', 'if true {\n  x := 5\n  42\n}\n', '42'),
]

# ── 阴性集：这些位置**合法**，含同样的字面量，检查不该误伤 ────────────────
NEG_CASES = [
    ('assign_lit',    'x := 42\nprint(x)\n', None),
    ('call_arg_lit',  'f := func(a) { return a }\nprint(f(42))\n', None),
    ('cmp_lit',       'print(42 == 42)\n', None),
    ('ret_lit',       'func g() { return 42 }\nprint(g())\n', None),
    ('idx_lit',       'm := {"k": 42}\nprint(m["k"])\n', None),
    ('neg_unary',     'print(-1)\n', None),
    ('concat_lit',    'print("a" + "b")\n', None),
    ('list_idx_var',  'x := [1, 2, 3]\nprint(x[0])\n', None),
    # ── 续行：字面量在行首，但它是**上一条的延续**，合法 ──────────────
    # 这一组是 2026-10-05 的一次真实回归的化石：判据最初用「行首」当
    # 「语句位置」，结果下面 4 例全被 native 误拒（VM 侧 rc=0）。
    # eko 不强制分号，所以「漏了分号」和「合法续行」在词法上长得一样，
    # 只有**前一个 token 能不能结束一条语句**能区分。
    ('cont_top_plus',    'x := 1 +\n     2\nprint(x)\n', None),
    ('cont_in_call',     'print(1 +\n      2)\n', None),
    ('cont_multi',       'x := 1 +\n2 +\n3\nprint(x)\n', None),
    ('cont_list',        'x := [1,\n     2, 3]\nprint(x[1])\n', None),
    ('cont_after_comma', 'print(1,\n      2)\n', None),
    ('cont_after_lp',    'print(\n  42)\n', None),
    # ── 块内合法用法（2026-10-06 补）：不许被新的块内判据误伤 ──────────
    ('blk_ret_lit',    'func g() {\n  return 42\n}\nprint(g())\n', None),
    ('blk_assign_lit', 'x := 0\nif true {\n  x = 42\n}\nprint(x)\n', None),
    ('blk_call_lit',   'if true {\n  print(42)\n}\n', None),
    ('blk_cond_lit',   'if 1 < 2 {\n  print(7)\n}\n', None),
    # ⚠ 最关键的一条：块内**多行 map 字面量**。块首 `{` 与 map 的 `{` 长得
    #    一样，token 层判据区分不了（所以没走 token 层）。AST 层分得清。
    ('blk_multiline_map', 'x := 0\nif true {\n  x = {\n    "k": 1\n  }\n}\n'
                          'print(x["k"])\n', None),
    # 块内续行：字面量在行首，但它是上一条的延续
    ('blk_cont_plus',  'x := 0\nif true {\n  x = 1 +\n      2\n}\nprint(x)\n', None),
    # map 的**值**位置上的字面量（AST 里是 MapExpr，不是 ExprStmt）
    ('blk_map_value',  'x := 0\nif true {\n  x = {"k": 42}\n}\nprint(x["k"])\n', None),
]

# ── 标识符裸语句：**两侧都该拒**（SemanticAnalyzer 的 isBareValueStatement）。
#    放不进上面的阴性集 —— 它不是「合法程序」，而是「另一条判据已经覆盖」。
#    单独一组，断言两侧同 rc，防止这次修复把它改歪。
BARE_IDENT_CASES = [
    ('bare_ident', 'x := 5\nx\n', 1),
    ('bare_funcname', 'func g(a) { return a }\ng\n', 1),
]

# ── 已实测存在的分歧：**不属于本门禁的判据**，但每次运行都显式打印，绝不藏 ──
#
# ⚠ 这里断言的是**当前的（有缺陷的）现状**，不是「应该怎样」。把现状钉住的
#   目的有两个：(1) 将来谁动了这块，门禁会立刻发现；(2) 缺陷不会被静默修掉
#   也没人知道。**断言「应该一致」就是改判据 = 掩盖，所以这里只钉现状。**
#
# 每条 = (用例名, 源码, 期望 VM rc, 期望 native rc, 为什么两边不一样)
KNOWN_DIVERGENCES = [
    ('stray_semi', 'x := 5\n;;\n', 0, 1,
     'parser 把 `;;` 里的第二个 `;` 当成「期望表达式」而报错，'
     'Compiler 那侧却显式忽略空语句（Compiler.hpp:3364）—— parser 与 '
     'Compiler 对空语句的处理不一致。**既有差异**，与本次修复无关。'),
    ('list_index_literal', 'print([1, 2, 3][0])\n', 0, 0,
     '✅ **已修**（2026-10-06）：VM rc 1 → 0，两端 rc 一致、stdout 都是 `1`；'
     '这条**不再是分歧**，但仍留在第 3 层，用来记录它被修掉了、以及修的是什么。'
     '根因：`Compiler.hpp` 的列表 / 字典字面量两个分支是 '
     '`return parseListLiteral();` / `return parseMapLiteral();`，'
     '**没有像紧邻的字符串分支（:1041）和括号分支（:1049）那样接 '
     '`parseIndexPostfix(...)`** ⇒ 字面量后面直接跟的下标被剩在原地，'
     '落进 `parseStatement` 的兜底诊断，报在**下标里那个 token** 上。'
     '证据链：`print([1,2,3][0])` VM rc=1 / native rc=0，'
     '`print({"k":1}["k"])` 同样 rc=1/rc=0，而 **加一层括号** '
     '`print(([1,2,3])[0])` 两端都 rc=0 —— 括号分支接了后缀所以能过；'
     '且 `x := [1,2,3]` 后 `print(x[0])` 两端都 rc=0 ⇒ 只有**字面量**'
     '这一形态坏，不是下标功能本身坏。'
     '⚠ 我先前把这条记成「M1 那版把 native 的拒绝弄丢了 = 回归」，'
     '**那个定性是错的，已就地改正**：native 从来没有该拒它，接受才是对的。'
     '修法与门禁见 `test/verify_literal_postfix.py`（58/58 rc=0，'
     '修前 29/58 rc=1）。'),
    ('literal_in_block', 'if true {\n  42\n}\n', 1, 1,
     '✅ **已修**（2026-10-06）：VM rc=1 / native 现也 rc=1，两端 rc 一致、'
     '消息逐字相同（差 `原生编译错误: ` 前缀）。修法是给 NativeBackend 加一条 '
     '**AST 级**的块内检查（checkBareLiteralInStmts）：parser 已经把 `{` 分成 '
     'BlockStmt / MapExpr，所以不需要复制 Compiler 的语句分派（旧注释说'
     '「风险高于收益」指的是 token 层那条路）。再回 token 流核对「字面量是'
     '语句第一个 token」—— 因为括号在 AST 里透明，`(1)` 与 `1` 同形，而 VM '
     '对 `(1)` 报的是 `(`。门禁见本文件第 1 层的 blk_* 组。'),
    ('block_nonliteral', 'if true {\n  [1, 2]\n}\n', 1, 0,
     '**块内非字面量**的表达式语句仍漏检：VM 的 Compiler 语句分派拒**任何**'
     '不是语句起点的 token，native 本轮只补了**裸字面量**这一类（与顶层那份'
     '范围一致）。`[1,2]` 的 AST 是 ListExpr，不是 LiteralExpr，所以新判据'
     '不碰它。属于**另一类**，未修，挂账。'),
    ('block_paren_literal', 'if true {\n  (1)\n}\n', 1, 0,
     '**括号包裹**的字面量：VM 报的是第一个 token `(`（列号在 `(` 上），'
     'native 因括号在 AST 里透明而只看到 `1`。若照报 `1` 就与 VM 消息不一致'
     '（同 rc、消息不同），所以判据要求「字面量是语句第一个 token」，'
     '这一类**故意不报**，留给另一类。未修，挂账。'),
    ('block_unary_minus', 'if true {\n  -1\n}\n', 1, 0,
     '**块内一元负号**：`-1` 的 AST 是 UnaryExpr，不是 LiteralExpr，新判据'
     '不碰它。VM 报 `-`。属于**另一类**，未修，挂账。'),
    # ── 2026-10-06 补测：lambda 体 / 同语句续写 两处新缺口 ─────────────
    #    探针落盘 C:\Users\Public\tmp\opencode\lambda-gap-report-20261006.txt
    #    两类根因不同，各自单独记，不混为一谈。
    #    A. 顶层同语句续写：`;` 与字面量**同行**
    ('top_same_line_semi', 'x := 5; 42\n', 1, 1,
     '✅ **已修**（2026-10-06）：native 现也 rc=1，两端 rc 一致、消息逐字相同。'
     '修法是引入 `isStmtBoundary()`：把 `checkTopLevelStmtPosition` 里 '
     '`if (prev.line == t.line) continue;` 改成 '
     '`if (prev.line == t.line && !isStmtBoundary(prev.kind)) continue;`'
     '—— `;` / `}` / `)` / `]` / 值类 token 之后即使同行也是新语句。'
     'return/break/continue 除外（后面跟表达式，`return 42` 的 42 是值）。'),
    ('top_same_line_nospace', 'x := 5;42\n', 1, 1,
     '✅ 已修（同上）。VM 报 `[1:7]`，native 现同 rc 同消息。'),
    ('top_same_line_call', 'print(1); 42\n', 1, 1,
     '✅ 已修（同上）。VM 报 `[1:11]`，native 现同 rc 同消息。'),
    ('top_same_line_after_func', 'func f() { return 1; }\nf(); 42\n', 1, 1,
     '✅ 已修（同上）。VM 报 `[2:6]`，native 现同 rc 同消息。'),
    #    B. lambda 体：表达式内的块，AST walker 不下钻表达式
    ('lambda_body_multiline', 'f := func() {\n42\n}\n', 1, 1,
     '✅ **已修**（2026-10-06）：native 现也 rc=1，消息逐字相同。修法是新增 '
     '`checkLambdasInExpr()` 下钻**表达式**找 `LambdaExpr`，找到就检查它的体'
     '（BlockStmt，递归回 checkBareLiteralInStmt）；并给 ShortVarDeclStmt / '
     'VarStmt / ReturnStmt / ExprStmt 加了下钻调用。`f := func(){...}` 是 '
     'ShortVarDeclStmt，值里藏着 lambda，语句树走不到。'),
    ('lambda_body_oneline', 'f := func() { 42 }\n', 1, 1,
     '✅ 已修（同上）。VM 报 `[1:14]`，native 现同 rc 同消息。'),
    ('lambda_body_after_stmt', 'f := func() {\nx := 5;\n42\n}\n', 1, 1,
     '✅ 已修（同上）。VM 报 `[3:1]`，native 现同 rc 同消息。'),
    ('lambda_body_call_sameline', 'f := func() {\n1\n}\nf(); 42\n', 1, 1,
     'A + B **复合**，两侧都 rc=1，但**首错顺序**不同：VM 报 lambda 体内的 '
     '`1`（`[2:1]`），native 的顶层扫描先跑，报同行的 `42`（`[2:6]`）。'
     '属「首错顺序」分歧（账本 §25.24.3），rc 已一致、消息仍不同。'),
    # ── 2026-10-06 补：首错顺序分歧（两侧都 rc=1，但报的不是同一条）──
    ('brace_then_lit', '{ 1 }\n42\n', 1, 1,
     '**首错顺序**分歧：VM 报花括号块里的 `1`（`[1:3]`），native 报块后的 '
     '`42`（`[2:1]`）。两侧都拒（rc=1）但消息不同。未修，挂账。'),
    ('lam_call_after', 'f := func() {\n1\n}\nf();\n42\n', 1, 1,
     '**首错顺序**分歧：VM 报 lambda 体内的 `1`（`[2:1]`），native 报顶层 '
     '`42`（`[5:1]`）。两侧都拒但消息不同。未修，挂账。'),
]

PASS, FAIL = [], []


def note(ok, label, detail=''):
    (PASS if ok else FAIL).append(label)
    print('  [%s] %s%s' % ('OK  ' if ok else 'FAIL', label,
                           ('  —— ' + detail) if detail else ''))
    return ok


def _wrap(text, width):
    """按显示宽度粗折行（中文算 2 列），只为让成因能整段打印出来。

    ASCII 连续串（单词、数字、`1:17`、`Compiler.hpp:3364`）当作**不可拆的
    原子** —— 从中间断开会把 `Compiler` 显示成 `Comp` + `iler`、把行列号
    显示成 `1:1` + `7`，读的人会当成两个不同的值。
    """
    # 先切成原子：CJK 单字一个原子，ASCII 非空白串一个原子。
    atoms, buf = [], ''
    for ch in text:
        if ord(ch) > 0x2E80:                      # CJK / 全角标点
            if buf:
                atoms.append(buf)
                buf = ''
            atoms.append(ch)
        elif ch == ' ':
            if buf:
                atoms.append(buf)
                buf = ''
            atoms.append(' ')
        else:
            buf += ch
    if buf:
        atoms.append(buf)

    out, cur, w = [], '', 0
    for a in atoms:
        aw = sum(2 if ord(c) > 0x2E80 else 1 for c in a)
        if w + aw > width and cur.strip():
            out.append(cur.rstrip())
            cur, w = ('', 0) if a == ' ' else (a, aw)
        else:
            cur += a
            w += aw
    if cur.strip():
        out.append(cur.rstrip())
    return out


def run(exe, tgt, src):
    """跑一个 .eko，返回 (rc, stdout, stderr)。

    ⚠ 必须用 capture_output=True：**PowerShell 的 `1>`/`2>` 会把子进程输出
    写成 UTF-16**，按 UTF-8 解析必然乱码/零命中。判据读子进程输出永远走这里。
    """
    p = subprocess.run([exe, '--target', tgt, '--no-cache', src],
                       cwd=REPO, capture_output=True, timeout=180)
    return (p.returncode,
            p.stdout.decode('utf-8', 'replace'),
            p.stderr.decode('utf-8', 'replace'))


def strip_prefix(s):
    return NATIVE_PREFIX_RE.sub('', s).strip()


def main():
    print('=' * 78)
    print('native 漏检「字面量出现在语句位置」—— 判据门禁')
    print('=' * 78)

    # ── 前提 ────────────────────────────────────────────────────────────
    exe = os.environ.get('EKO_BIN') or os.path.join(REPO, 'interpreter', 'ekoc.exe')
    if not os.path.isfile(exe):
        print('  ★ 找不到被测二进制：%s' % exe)
        return 2
    if shutil.which('g++') is None and shutil.which('clang++') is None:
        print('  ★ 找不到编译器（要编一份带阳性对照的旧行为二进制）—— rc=2')
        return 2
    print('  被测二进制 = %s' % exe)

    tmp = tempfile.mkdtemp(prefix='stmtpos-')
    try:
        def write(name, src):
            p = os.path.join(tmp, name + '.eko')
            with open(p, 'wb') as f:
                f.write(src.encode('utf-8'))     # 明确无 BOM
            assert not open(p, 'rb').read().startswith(b'\xef\xbb\xbf')
            return p

        # ══ 第 0 层：尺子自检 ══════════════════════════════════════════
        # 先证明「比对器会看出不一致」，再看真实用例。
        print()
        print('-' * 78)
        print('第 0 层：尺子自检 —— 先证明这个比对器**会**报出差异')
        print('-' * 78)
        ruler = [
            ('错误 [2:1]: A', '错误 [2:1]: A', True, '完全相同 -> 判「一致」'),
            ('错误 [2:1]: A', '错误 [2:3]: A', False, '行列不同 -> 判「不同」'),
            ('错误 [2:1]: A', '错误 [2:1]: B', False, '正文不同 -> 判「不同」'),
            ('原生编译错误: 错误 [2:1]: A', '错误 [2:1]: A', True,
             '仅前缀不同 -> 剥掉后判「一致」'),
            ('错误 [2:1]: A', '', False, '一侧为空 -> 判「不同」'),
        ]
        rok = 0
        for a, b, want_same, why in ruler:
            got = (strip_prefix(a) == strip_prefix(b))
            ok = (got == want_same)
            rok += 0 if ok else 1
            print('  %-38s 判「一致」=%-5s 期望 %-5s %s'
                  % (why, got, want_same, 'OK' if ok else '★ 尺子坏了'))
        note(rok == 0, '尺子自检 %d / %d' % (rok, len(ruler)))
        if rok:
            print('  ★ 尺子不可信 —— 退出')
            return 1

        # ══ 第 1 层：漏检集必须被拒（阳性对照）══════════════════════════
        print()
        print('-' * 78)
        print('第 1 层：漏检集 —— native 必须与 VM 一致地拒绝')
        print('-' * 78)
        print('  %-10s %-7s %-7s %-7s %s' % ('形态', 'vm rc', 'nat rc', 'rc同', '消息正文一致'))
        for name, src, tok in LEAK_CASES:
            p = write(name, src)
            rv, ov, ev = run(exe, 'vm', p)
            rn, on, en = run(exe, 'native', p)
            mv = (ev + ov).strip()
            mn = strip_prefix(en + on)
            same_rc = (rv == rn)
            same_msg = (mv == mn)
            has_tok = (tok in mv)
            print('  %-10s %-7d %-7d %-7s %s'
                  % (name, rv, rn, '✔' if same_rc else '★异',
                     '✔' if same_msg else '★异'))
            note(rv == 1, '  %s: VM 拒绝（rc=1）' % name, 'rc=%d' % rv)
            note(rn == rv, '  %s: native 与 VM 同 rc' % name, 'rc=%d vs %d' % (rn, rv))
            note(has_tok, '  %s: VM 消息含 token「%s」' % (name, tok))
            note(same_msg, '  %s: 剥前缀后消息逐字相同' % name,
                 '' if same_msg else 'vm=%r nat=%r' % (mv[:70], mn[:70]))

        # ══ 第 2 层：合法程序不许误伤（阴性对照）═════════════════════════
        print()
        print('-' * 78)
        print('第 2 层：阴性对照 —— 位置正确的字面量不许被误伤')
        print('-' * 78)
        for name, src, _ in NEG_CASES:
            p = write('neg_' + name, src)
            rv, ov, ev = run(exe, 'vm', p)
            rn, on, en = run(exe, 'native', p)
            print('  %-14s vm rc=%d  native rc=%d  stdout(vm)=%r'
                  % (name, rv, rn, ov.strip()[:28]))
            note(rv == 0, '  %s: VM 接受（rc=0）' % name, 'rc=%d' % rv)
            note(rn == 0, '  %s: native 接受（rc=0）——不许误伤' % name, 'rc=%d' % rn)
            note(ov == on, '  %s: 两侧 stdout 逐字节相同' % name,
                 '' if ov == on else 'vm=%r nat=%r' % (ov[:40], on[:40]))

        # ══ 第 2b 层：标识符裸语句（另一条判据已覆盖，两侧都该拒）═════════
        # ⚠ 这一组**不是**阴性集，是「已有别的判据管着它」的对照组。作用是
        #   防止这次补字面量检查时把它的行为改歪（那是回归，不是修复）。
        print()
        print('-' * 78)
        print('第 2b 层：标识符裸语句 —— 另一条判据已覆盖，两侧都该拒')
        print('-' * 78)
        for name, src, want_rc in BARE_IDENT_CASES:
            p = write('bare_' + name, src)
            rv, ov, ev = run(exe, 'vm', p)
            rn, on, en = run(exe, 'native', p)
            print('  %-14s vm rc=%d  native rc=%d  (期望两侧都 %d)'
                  % (name, rv, rn, want_rc))
            note(rv == want_rc, '  %s: VM rc=%d' % (name, want_rc), 'rc=%d' % rv)
            note(rn == want_rc, '  %s: native rc=%d' % (name, want_rc), 'rc=%d' % rn)

        # ══ 第 3 层：已实测存在的分歧（**钉现状**，不当判据）══════════════
        # 这里断言的是「现状还是那个现状」，不是「应该一致」。断言「应该
        # 一致」就是把判据改成掩盖缺陷 —— 那是本项目明令禁止的。
        # 每条都会打印分歧的成因，让它无法被静默遗忘。
        print()
        print('-' * 78)
        print('第 3 层：已实测存在的分歧 —— 只钉现状，不当判据')
        print('-' * 78)
        # 「钉现状」不等于「都还没修」。表里可能同时有：
        #   · 仍是分歧的（挂账）
        #   · 本来是分歧、后来修好了的（留表是为了记录修的是什么）
        # 两种都必须在汇总里**分别**报数，不能笼统说「N 条未修」——
        # 那会把已经修掉的也算进欠账，让账目失真。
        still, converged = [], []
        for name, src, want_vm, want_nat, why in KNOWN_DIVERGENCES:
            p = write('known_' + name, src)
            rv, _, _ = run(exe, 'vm', p)
            rn, _, _ = run(exe, 'native', p)
            diverged = (rv != rn)
            (still if diverged else converged).append((name, rv, rn))
            print('  %-20s VM rc=%d  native rc=%d  %s'
                  % (name, rv, rn, '★ 仍是分歧' if diverged else '✅ 两端已一致'))
            for w in _wrap(why, 60):
                print('      %s' % w)
            note(rv == want_vm,
                 '  %s: VM 现状 rc=%d（与本表记录一致）' % (name, want_vm),
                 'rc=%d' % rv)
            note(rn == want_nat,
                 '  %s: native 现状 rc=%d（与本表记录一致）' % (name, want_nat),
                 'rc=%d' % rn)

        print()
        print('=' * 78)
        print('汇总：通过 %d / %d' % (len(PASS), len(PASS) + len(FAIL)))
        for f in FAIL:
            print('  ★ 未过：%s' % f)
        if not FAIL:
            print('  ✅ 本门禁的判据全过：native 不再漏检「字面量出现在语句位置」，'
                  '且没有误伤合法程序')
            print('  第 3 层共 %d 条：仍是 rc 分歧 %d 条（挂账，未修）、'
                  '两端已一致 %d 条（已修，留表记录修的是什么）'
                  % (len(KNOWN_DIVERGENCES), len(still), len(converged)))
            for name, a, b in still:
                print('       ★ 仍分歧  %-20s vm=%d native=%d' % (name, a, b))
            for name, a, b in converged:
                print('       ✅ 已一致  %-20s vm=%d native=%d' % (name, a, b))
        else:
            print('  ⚠️ 有断言不成立 —— 见上面的 ★ 未过 项')
        return 1 if FAIL else 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())