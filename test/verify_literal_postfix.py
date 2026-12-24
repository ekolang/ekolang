#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""门禁：字面量后直接跟后缀（下标 / 切片 / 字段）必须被接受，且两端一致。

缺陷本体
--------
`interpreter/compiler/Compiler.hpp` 的 primary 表达式分派里：

    字符串字面量   :1041   return parseIndexPostfix(reg);      ← 接了
    括号表达式     :1049   return parseIndexPostfix(reg);      ← 接了
    列表字面量     :1054   return parseListLiteral();          ← **没接**
    字典字面量     :1058   return parseMapLiteral();           ← **没接**

⇒ 字面量后面直接跟 `[` 时，下标被剩在原地，parseStatement 末尾的兜底诊断
   报在**下标里的那个 token** 上：`print([1, 2, 3][0])` 得到
   「错误 [1:17]: 这一行不该出现 0」—— 把一个合法程序判成非法。

**决定性证据（不是推理）**：加一层括号就通过了 ——
`print(([1, 2, 3])[0])` 走的是括号分支（接了后缀），两端都 rc=0。
而 `x := [1,2,3]` 后 `print(x[0])` 两端都 rc=0
⇒ 只有「**字面量**后面直接跟后缀」这一形态坏，不是下标功能本身坏。

本文件的四条硬要求
------------------
1. **尺子能响（阳性对照）**：修之前本门禁必须**红**（第 1 层 6 例全红）。
   若修完仍红，那是尺子坏了，不是不合格。
   实测（2026-10-06）：修前 `ce82be5c` 上 26/50、rc=1；修后 `bac07e6a` 上全绿。
2. **尺子不许恒真**：第 0 层先自证比对器**会**报出差异（含 CRLF 归一化）。
3. **不许放宽成什么都接受**：第 2 层钉住 4 类**仍必须被拒**的程序。
   没有这一条，一个「见到 `[` 就跳过 token」的错检查也能骗过判据。
4. **判据与被测不同源**：判据是本文件自己写的用例 + 自己写的比对器，
   不用 `ci_check.py` / `diff_backends.py` / `verify_errmsg.py` 的任何产物。
   期望输出**硬编码**在表里，不靠「与 native 相同」来定义正确 ——
   native 只是**旁证**，第 1 层同时断言「两端 stdout 逐字节相同」。

跑法（cwd 必须是仓根）：
    python -X utf8 test/verify_literal_postfix.py
可用 EKO_BIN 指定被测二进制（默认 interpreter/ekoc.exe）。

退出码：0 本门禁判据全过；1 有断言不成立；2 前提不满足。
"""

import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CRLF = re.compile(r'\r\n?')

# native 后端把诊断包在这一层前缀里。比消息前必须剥掉，否则比的是包装纸。
# 与 `verify_native_stmt_position.py` 用的是同一条正则（两处规则必须一致）。
PREFIX = re.compile(r'^(?:原生编译错误|native backend 生成异常)\s*[:：]\s*', re.M)

PASS, FAIL = [], []


def note(ok, label, detail=''):
    (PASS if ok else FAIL).append(label)
    print('  [%s] %s%s' % ('OK  ' if ok else 'FAIL', label,
                           ('  ' + detail) if detail else ''))
    return ok


def norm(s):
    """归一化行尾后去首尾空白。CRLF/LF 差异不算语义差异。"""
    return CRLF.sub('\n', s).strip()


def run(exe, tgt, src):
    """跑一个 .eko，返回 (rc, stdout, stderr)。

    必须用 capture_output=True：PowerShell 的 `1>` / `2>` 会把子进程输出
    写成 UTF-16，按 UTF-8 解析必然乱码 / 零命中。
    """
    p = subprocess.run([exe, '--target', tgt, '--no-cache', src],
                       cwd=REPO, capture_output=True, timeout=180)
    return (p.returncode,
            p.stdout.decode('utf-8', 'replace'),
            p.stderr.decode('utf-8', 'replace'))


# ══ 第 1 层：这些形态**必须被接受**（修之前全红）═══════════════════
# (用例名, 源码, stdout 期望值)
ACCEPT = [
    ('list_idx',      'print([1, 2, 3][0])\n',              '1'),
    ('map_idx',       'print({"k": 7}["k"])\n',             '7'),
    ('list_idx_expr', 'print([1 + 1][0])\n',                 '2'),
    ('nested_list',   'print([[1, 2], [3, 4]][1][0])\n',     '3'),
    ('nested_map',    'print({"a": {"b": 7}}["a"]["b"])\n',  '7'),
    ('list_slice',    'print([1, 2, 3][0:2])\n',             '[1, 2]'),
]

# ══ 第 2 层：这些**仍必须被拒**（不许因为放宽而变成静默接受）══════
# (用例名, 源码, 拒的形态, 参数)
#
# ⚠ 两种「拒」的形态，必须分开断言 —— 这是实测逼出来的，不是先有设计：
#
#   rej_rc    以**退出码**拒。两侧都必须 rc=1。
#   rej_msg   以**诊断**拒。native rc 必须 1；VM 这边 rc 是 0，
#             因为「运行期错误被当成值交给 print」⇒ 退出码丢了。
#             那是**既有** VM 语义缺陷（详见第 3 层 swallow_call_* 四条：
#             字符串 / 整数字面量在**修复前**就已经是 (0, 1)）。
#             本门禁对这条只断言「VM 必须明确报出运行期错误」这一句，
#             **不许**因为它 rc=0 就把它当「静默接受」放过去 ——
#             它 rc=0 恰恰是另一条要修的东西，不是可以放过的理由。
#
# ⚠ 为什么第 2 层不整体断言「两端消息逐字相同」：本门禁拥有的不变量是
#   「rc」+「该拒的没被放过」。消息措辞一致性是**另一条**判据
#   （`verify_native_stmt_position.py` 剥前缀后逐字比、`verify_errmsg.py`
#   管文案质量），塞进本门禁只会得到一个**永远红**的判据，
#   进而诱使我为了让门禁变绿去改被测对象。
#   实测（2026-10-06，mp_msgs.py）四条剥 `原生编译错误: ` 前缀后的比对：
#     bare_literal  130 == 130 字符，**逐字相同** ⇒ 额外断言消息逐字一致
#     empty_index   行列相同、措辞不同（全角/半角括号） ⇒ 已钉进第 3 层
#     map_stmt      **行列与诊断都不同**（[1:2] vs [1:5]） ⇒ 已钉进第 3 层
#     call_on_list  native 是 1166 字符的 g++ 失败转储 ⇒ 已钉进第 3 层
STILL_REJECT = [
    ('call_on_list', 'print([1, 2, 3](0))\n',
     # ｜2026-10-06 由 rej_msg 改为 rej_rc：
     # 原来这一条用 rej_msg（VM rc 由 0 变 1 就算过，只要报出了那句话），
     # 因为当时 VM **丢退出码**。退出码那个缺陷已修（见第 3 层
     # swallow_call_* 四条），两端现在都是 rc=1，所以可以收紧成 rej_rc
     # —— **判据变严，不是变松**：原来 rc=0 也放过，现在必须 rc=1。
     'rej_rc', 1),
    ('empty_index',  'x := [1, 2]\nprint(x[])\n', 'rej_rc', 1),
    ('bare_literal', 'x := 5\n42\n',               'rej_rc', 1),
    ('map_stmt',     '{"a": 1}\n',                  'rej_rc', 1),
]

# 只有这一条实测「剥前缀后两端消息逐字相同」，所以只有它断言消息一致。
MSG_IDENTICAL = {'bare_literal'}

# ══ 第 3 层：**已实测存在**的分歧 / 既有缺陷，只钉现状，不当判据 ════
# (用例名, 源码, 期望 VM rc, 期望 native rc, 成因)
KNOWN = [
    ('dot_on_list', 'print([1, 2, 3].len)\n', 0, 0,
     '本缺陷修复**顺带**让 `.` 后缀对列表字面量可用 ⇒ 这一条从 vm=1/nat=0 '
     '变成两端都 rc=0、stdout 都是 nil（`.len` 是**不存在的字段**，'
     '取值得 nil，与 map 上取不存在字段同语义）。'
     '本语言取列表长度的正解是 len(x)，不是 x.len。'
     '实测两端 stdout 逐字节相同（dotlen_probe.py，6/6 一致）。'
     '⇒ 这条**不再是分歧**，仍留在表里是为了记录它被本次修复改动过。'),

    ('unclosed_list', 'print([1, 2, 3\n', 0, 1,
     '**反向分歧**：VM 静默补上右括号、rc=0 并打印 [1, 2, 3]，'
     'native 拒绝（rc=1）。根因在 parseListLiteral 的收尾容错，'
     '与本缺陷无关。未修，挂账。'),

    # ↓↓↓ 「运行期错误被当成值 ⇒ 退出码仍是 0」这一族。
    # 字符串 / 整数两条并排，是为了**证明这一族是既有的**、
    # 不是本次修复开的口子：它们在修复前二进制（sha16=ce82be5c）
    # 上就已经是 (0, 1)，修复前后逐字节相同。
    #
    # ｜2026-10-06：四条全部由 (0, 1) 改为 (1, 1) —— 这一族**已修**。
    # 根因（已读代码确认）：VMOptimized 的这条分支只把诊断打到 stderr、
    # 没设 error_message ⇒ Interpreter::captureVMError() 看不到失败
    # ⇒ main.cpp 按 success=true 返回 0。修复是给该分支补设 error_message，
    # **stderr 上的诊断原文一个字节都没改**，只是退出码变成 1。
    # 修复后两端终于一致（此前 native 一直是 1，VM 是 0）。
    # 判据 test/verify_errcode.py 第 1 层（4 条形态）。
    ('swallow_call_str', 'print("abc"(0))\n', 1, 1,
     '**已修（2026-10-06）**：诊断仍打 stderr（原文不变），但 '
     'error_message 现在被设上 ⇒ 退出码由 0 变 1，与 native 一致。'
     '本条此前是「脚本 / CI 会把失败当成功」的典型形态。'),

    ('swallow_call_int', 'print(5(0))\n', 1, 1,
     '同上，整数字面量被调用。｜2026-10-06 已修，rc 由 0 改为 1。'),

    ('swallow_call_list', 'print([1, 2, 3](0))\n', 1, 1,
     '本缺陷修复**把列表字面量归入了这一既有族**：修复前它被更早的语法错误'
     '挡住（rc=1「这一行不该出现 0」），修复后走的是与字符串 / 整数'
     '**完全相同**的路径（同一句「试图调用一个不是函数的值」）。'
     '⇒ 修复前列表/字典是四类字面量里**唯一**因缺后缀而行为不一致的，'
     '修复后四类**统一**。'
     '｜2026-10-06 这一族整体已修，本条 rc 由 0 改为 1。'),

    ('swallow_call_map', 'print({"k": 1}(0))\n', 1, 1,
     '同上，字典字面量被调用。｜2026-10-06 已修，rc 由 0 改为 1。'),

    ('msg_empty_index', 'x := [1, 2]\nprint(x[])\n', 1, 1,
     '两端 rc 一致、行列相同（[2:9]）、核心词相同，但措辞不同：'
     'VM 用全角括号「（遇到 ... ）」，native 用半角括号并多一行'
     '「语法错误（parser 报 hadError）」。与本缺陷无关，未修，挂账。'),

    ('msg_map_stmt', '{"a": 1}\n', 1, 1,
     '两端 rc 一致但**报的位置和诊断都不同**：VM 报 [1:2]'
     '「这一行不该出现 a（它出现在语句位置上）…」，'
     "native 报 [1:5]「期望表达式 (遇到 ':')」。"
     '⇒ 两端对「错在哪」的判断不一致，属真实分歧。与本缺陷无关，未修，挂账。'),

    ('msg_dump_on_call', 'print([1, 2, 3](0))\n', 1, 1,
     '两端都拒了，但**诊断质量差 8 倍**：VM 145 字符，第一句就说清了'
     '「试图调用一个不是函数的值（这里是 [1, 2, 3]）」；'
     'native 1166 字符 —— 头两行是「C++ 编译失败 (rc=1)，中间文件已保留: …」，'
     '中间是 eko 层提示，**再往后整段转储 g++ 输出**'
     '（含生成的 .cpp 源码与行号）。用户要看的诊断被埋在中间。未修，挂账。'
     '｜2026-10-06 rc 由 0 改为 1（与本族四条同一个修复）；'
     '**诊断长度的落差仍然存在**，那一条未修。'),
]


def main():
    print('=' * 78)
    print('字面量后直接跟后缀 —— 门禁')
    print('=' * 78)

    exe = os.environ.get('EKO_BIN') or os.path.join(REPO, 'interpreter', 'ekoc.exe')
    if not os.path.isfile(exe):
        print('  找不到被测二进制：%s' % exe)
        return 2
    raw = open(exe, 'rb').read()
    print('  被测二进制 = %s' % exe)
    print('    sha256 = %s' % hashlib.sha256(raw).hexdigest())
    print('    字节   = %d' % len(raw))

    tmp = tempfile.mkdtemp(prefix='litpost-')
    try:
        def write(name, src):
            path = os.path.join(tmp, name + '.eko')
            with open(path, 'wb') as f:
                f.write(src.encode('utf-8'))       # 明确无 BOM
            # 自证无 BOM：BOM 会被词法器当成 U+FEFF 报「无法识别的字符」，
            # 那就变成在测一个假的失败。
            assert not open(path, 'rb').read().startswith(b'\xef\xbb\xbf')
            return path

        # ══ 第 0 层：尺子自检 ══════════════════════════════════════
        print()
        print('-' * 78)
        print('第 0 层：尺子自检 —— 先证明比对器**会**报出差异')
        print('-' * 78)
        ruler = [
            ('a\nb\n', 'a\nb\n', '1', True,  '完全相同'),
            ('a\nb\n', 'a\nb',   '1', True,  '仅差末尾换行 -> 归一化后相同'),
            ('a\r\nb\r\n', 'a\nb\n', '1', True, 'CRLF vs LF -> 相同'),
            ('1\n', '2\n',       '1', False, '输出不同 -> 判「不同」'),
            ('',     '1\n',      '1', False, '一侧为空 -> 判「不同」'),
        ]
        bad = 0
        for ov, on, rv, want_same, why in ruler:
            got = (norm(ov) == norm(on) and int(rv) == 1)
            ok = (got == want_same)
            bad += 0 if ok else 1
            print('  %-28s 判「两侧一致且 rc=1」=%-5s 期望 %-5s %s'
                  % (why, got, want_same, 'OK' if ok else '★ 尺子坏了'))
        note(bad == 0, '尺子自检 %d / %d' % (bad, len(ruler)))
        if bad:
            print('  ★ 尺子不可信 —— 退出')
            return 1

        # ══ 第 1 层：该被接受的必须被接受 ══════════════════════════
        print()
        print('-' * 78)
        print('第 1 层：字面量 + 后缀 —— 必须接受，且两端 stdout 逐字节相同')
        print('-' * 78)
        print('  %-16s %-5s %-5s %-11s %-11s %s'
              % ('用例', 'vm rc', 'nat rc', '期望', 'stdout(vm)', '判定'))
        for name, src, want in ACCEPT:
            path = write(name, src)
            rv, ov, ev = run(exe, 'vm', path)
            rn, on, en = run(exe, 'native', path)
            got = norm(ov)
            print('  %-16s %-5d %-5d %-11r %-11r %s'
                  % (name, rv, rn, want, got[:9],
                     '' if (rv == 0 and got == want) else '★'))
            note(rv == 0, '  %s: VM 接受（rc=0）' % name,
                 '' if rv == 0 else (ev.strip().splitlines() or [''])[0][:60])
            note(rn == 0, '  %s: native 接受（rc=0）' % name, 'rc=%d' % rn)
            note(rv == rn, '  %s: 两端同 rc' % name, 'vm=%d native=%d' % (rv, rn))
            note(got == want, '  %s: VM stdout == 硬编码期望 %r' % (name, want),
                 '' if got == want else '实得 %r' % got[:40])
            note(norm(on) == got, '  %s: 两端 stdout 逐字节相同' % name,
                 '' if norm(on) == got else 'vm=%r native=%r' % (got[:30], norm(on)[:30]))

        # ══ 第 2 层：仍必须被拒 ════════════════════════════════════
        print()
        print('-' * 78)
        print('第 2 层：仍必须被拒 —— 不许因为放宽而变成静默接受')
        print('-' * 78)
        for name, src, how, arg in STILL_REJECT:
            path = write('rej_' + name, src)
            rv, ov, ev = run(exe, 'vm', path)
            rn, on, en = run(exe, 'native', path)
            mv = norm(ev or ov)
            mn = norm(PREFIX.sub('', en or on))
            print('  %-14s vm rc=%d  native rc=%d  拒法=%s  VM 首句=%r'
                  % (name, rv, rn, how, mv[:32]))
            if how == 'rej_rc':
                note(rv == arg, '  %s: VM rc=%d' % (name, arg), 'rc=%d' % rv)
                note(rn == arg, '  %s: native rc=%d' % (name, arg), 'rc=%d' % rn)
            else:
                # rej_msg：VM 的退出码不作数，但**必须**明确报出这句话。
                # 这条分支现在没有任何用例在用（call_on_list 已收紧成 rej_rc），
                # 保留是为了将来出现「诊断必须逐字一致、退出码另说」的场景。
                note(rn == 1, '  %s: native rc=1（实测正确的那个）' % name, 'rc=%d' % rn)
                note(arg in mv, '  %s: VM 明确报出运行期错误 %r' % (name, arg),
                     '' if arg in mv else '实得 %r' % mv[:50])
                print('       VM 退出码 = %d（rej_msg 这一支不看退出码）' % rv)
            if name in MSG_IDENTICAL:
                note(mv == mn, '  %s: 剥前缀后两端消息逐字相同' % name,
                     '' if mv == mn else 'vm=%r native=%r' % (mv[:40], mn[:40]))
            else:
                print('       （两端消息逐字一致性不在本门禁范围 —— '
                      '实测差异已钉在第 3 层）')
                print('         VM  =%r' % mv[:44])
                print('         NAT =%r' % mn[:44])

        # ══ 第 3 层：已实测存在的分歧 / 既有缺陷，只钉现状 ══════════
        print()
        print('-' * 78)
        print('第 3 层：已实测存在的分歧 / 既有缺陷 —— 只钉现状，不当判据（挂账）')
        print('-' * 78)
        n_div = 0
        for name, src, want_vm, want_nat, why in KNOWN:
            path = write('known_' + name, src)
            rv, _, _ = run(exe, 'vm', path)
            rn, _, _ = run(exe, 'native', path)
            if rv != rn:
                n_div += 1
            kind = '仅消息分歧' if name.startswith('msg_') else 'rc 分歧'
            if rv == rn:
                flag = '两端 rc 一致'
            else:
                flag = '★ rc 分歧 vm=%d nat=%d' % (rv, rn)
            print('  %-20s VM rc=%d  native rc=%d  [%s]  %s'
                  % (name, rv, rn, kind, flag))
            print('      %s' % why)
            note(rv == want_vm, '  %s: VM 现状 rc=%d（与本表记录一致）'
                 % (name, want_vm), 'rc=%d' % rv)
            note(rn == want_nat, '  %s: native 现状 rc=%d（与本表记录一致）'
                 % (name, want_nat), 'rc=%d' % rn)

        print()
        print('=' * 78)
        print('汇总：通过 %d / %d' % (len(PASS), len(PASS) + len(FAIL)))
        for f in FAIL:
            print('  ★ 未过：%s' % f)
        if not FAIL:
            print('  ✅ 字面量后可直接跟下标 / 切片，两端 stdout 逐字节一致，')
            print('     且没有把该拒的变成静默接受')
            print('  ⚠️  第 3 层列着 %d 条，其中 %d 条仍是 rc 分歧（挂账，未修）：'
                  % (len(KNOWN), n_div))
            for name, _s, a, b, _w in KNOWN:
                if a != b:
                    print('       - %-20s  vm=%d native=%d' % (name, a, b))
        else:
            print('  ⚠️  有断言不成立 —— 缺口**仍在**')
        return 1 if FAIL else 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
