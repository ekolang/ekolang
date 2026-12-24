#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""分发表兜底闸 `op_bad_opcode` 的阳性对照门禁。

为什么需要这个文件
------------------
`interpreter/vm/VMOptimized.hpp` 里有一条「命中非法 opcode 就走诊断路径、绝不
jmp 到野地址」的兜底闸。它是安全闸，**安全闸必须被证明会响**—— 没被证明过的
安全闸只是一段没人反驳过的代码。

问题：合法字节码里每条指令的首字节必是已注册 opcode，所以**没法从 .eko 侧
构造出让它响的输入**（真要发生 pc 错位，那是不可复现的，不能当判据用）。
2026-10-05 那轮改动删掉了原来那个 `EKO_TEST_INJECT_DISPATCH_OP` 注入点，
删除理由里还写了一句并不存在的「用户裁定」，于是兜底闸在**一段时间内失去了
确定性阳性对照**。

本文件提供的办法：`-DEKO_TEST_POISON_OPCODE=<整数>` —— 建表全部完成后把**一个**
真 opcode 的表项改写成兜底标签。于是执行到该 opcode 的程序**确定性地**撞上
兜底闸，且 dispatch 热路径上不多花一个判断。

判据设计上的四条硬要求（本文件自己也要过）
----------------------------------------
1. **尺子必须能响（阳性对照）**：下毒版必须 rc!=0 且带标记，否则「测试通过」
   毫无意义。
2. **尺子不能恒真（阴性对照）**：未下毒版必须 rc=0 且**不含**该标记，否则标记
   出现在任何地方，这个检查就是永远绿的假闸。
3. **标记必须与真缺陷消息可区分**（防掩盖）：阳性对照命中时输出
   `RE_DISPATCH_POSITIVE_CONTROL:`，真缺陷是 `RE_DISPATCH: 非法 opcode ...`。
   两个不同前缀。这样阳性对照命中**不会**被误当成真缺陷，也不会掩盖真缺陷。
4. **判据不得与被测对象同源**：被测的是 C++ 二进制，判据是本文件独立编出来的
   两个二进制 + 独立读它们的 stdout/stderr/退出码。不用任何一方提供的脚本。

另外本文件还断言：
  · 默认构建**不定义**该宏（去产物里找标记字符串，找不到 = 该段没编进来）；
  · `static_assert` 真的能挡住越界下标（编一个 `-DEKO_TEST_POISON_OPCODE=9999`
    的，断言构建必须失败且消息含「越界」）。没有这条，宏写错就会静默下毒一个
    越界位置，读到别人的内存 —— 那比没有阳性对照更糟。

跑法（cwd 必须是仓根）：
    python -X utf8 test/verify_dispatch_guard.py

退出码：0 = 全过；1 = 有断言不成立；2 = 前提不满足（编译器缺/仓根不对）。
"""

import hashlib
import os
import shutil
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# OP_HALT = 114（用 dump_op 实测读出来的，不是数行推的）。下毒它 ⇒
# **任何**程序收尾时都确定性地撞上兜底闸，不需要挑特定用例。
POISON_OPCODE = 114
POISON_MACRO = 'EKO_TEST_POISON_OPCODE'

MARK_POS = 'RE_DISPATCH_POSITIVE_CONTROL'   # 阳性对照命中
MARK_REAL = 'RE_DISPATCH:'                 # 真·非法 opcode

# 默认构建里该标记字符串必须**不存在** —— 证明宏没被默认打开。
MARK_POS_B = MARK_POS.encode('utf-8')

PASS, FAIL = [], []


def note(ok, label, detail=''):
    (PASS if ok else FAIL).append(label)
    mark = 'OK  ' if ok else 'FAIL'
    print('  [%s] %s%s' % (mark, label, ('  —— ' + detail) if detail else ''))
    return ok


def find_cxx():
    """找一个能编 C++17 的编译器。找不到就 rc=2（前提不满足，不是失败）。"""
    for cand in ('g++', 'clang++'):
        exe = shutil.which(cand)
        if exe:
            return exe
    return None


def build(cxx, out_exe, extra_define, syntax_only=False):
    """编 ekoc。extra_define 为 None = 默认构建（不传 -D）。"""
    cmd = [cxx, '-std=c++17', '-O2', '-I', 'interpreter']
    if extra_define is not None:
        cmd += ['-D%s=%d' % (POISON_MACRO, extra_define)]
    if syntax_only:
        cmd += ['-fsyntax-only']
    else:
        cmd += ['-o', out_exe]
    cmd += ['interpreter/main.cpp', 'interpreter/console/console.cpp']
    if not syntax_only:
        cmd += ['-lws2_32']
    p = subprocess.run(cmd, cwd=REPO, capture_output=True, timeout=1800)
    return p.returncode, (p.stderr or b'').decode('utf-8', 'replace')


def run(exe, target, src):
    p = subprocess.run([exe, '--target', target, '--no-cache', src],
                       cwd=REPO, capture_output=True, timeout=180)
    return p.returncode, (p.stdout or b'').decode('utf-8', 'replace'), \
        (p.stderr or b'').decode('utf-8', 'replace')


def main():
    print('=' * 78)
    print('分发表兜底闸 op_bad_opcode —— 阳性对照门禁')
    print('=' * 78)
    print('  仓根   = %s' % REPO)
    print('  下毒值 = %d (OP_HALT)' % POISON_OPCODE)

    # ── 前提断言：不先确认前提，下面所有结论都是空断言 ──────────────────
    hdr = os.path.join(REPO, 'interpreter', 'vm', 'VMOptimized.hpp')
    if not os.path.isfile(hdr):
        print('  ★ 找不到 VMOptimized.hpp —— 前提不满足，rc=2')
        return 2
    htxt = open(hdr, encoding='utf-8', errors='replace').read()
    if POISON_MACRO not in htxt:
        print('  ★ 源码里没有 %s —— 阳性对照已被回退，rc=2' % POISON_MACRO)
        return 2
    if MARK_POS not in htxt:
        print('  ★ 源码里没有 %s —— 阳性对照会无法自报身份，rc=2' % MARK_POS)
        return 2
    cxx = find_cxx()
    if not cxx:
        print('  ★ 找不到 g++/clang++ —— 前提不满足，rc=2')
        return 2
    print('  编译器 = %s' % cxx)

    # 探针：最平凡的程序。阳性对照必须对它也响，否则「挑了个特例」不算数。
    tmpdir = tempfile.mkdtemp(prefix='dispguard-')
    probe = os.path.join(tmpdir, 'p.eko')
    with open(probe, 'wb') as f:
        f.write(b'print(1)\n')          # 明确不写 BOM（PowerShell 会写 BOM）
    assert not open(probe, 'rb').read().startswith(b'\xef\xbb\xbf')
    plain_exe = os.path.join(tmpdir, 'ekoc-plain.exe')
    poison_exe = os.path.join(tmpdir, 'ekoc-poison.exe')
    try:
        print()
        print('-' * 78)
        print('第 0 层：编译三个二进制')
        print('-' * 78)
        rc, err = build(cxx, plain_exe, None)
        if rc != 0:
            print(err[-2500:])
            print('  ★ 默认构建失败 rc=%d —— 前提不满足，rc=2' % rc)
            return 2
        note(True, '默认构建 rc=0', '%d 字节' % os.path.getsize(plain_exe))

        rc, err = build(cxx, poison_exe, POISON_OPCODE)
        if rc != 0:
            print(err[-2500:])
            print('  ★ 下毒构建失败 rc=%d' % rc)
            return 1
        note(True, '下毒构建 rc=0 (-D%s=%d)' % (POISON_MACRO, POISON_OPCODE),
             '%d 字节' % os.path.getsize(poison_exe))

        rc, err = build(cxx, '', 9999, syntax_only=True)
        sa_ok = (rc != 0 and '越界' in err)
        note(sa_ok, 'static_assert 挡住越界下标 9999（期望构建失败）',
             'rc=%d%s' % (rc, ('，消息含「越界」' if '越界' in err else '，★ 消息里没有「越界」')))

        print()
        print('-' * 78)
        print('第 1 层：阳性对照 —— 尺子必须会响')
        print('-' * 78)
        rp, op, ep = run(poison_exe, 'vm', probe)
        note(rp != 0, '下毒版 rc!=0（期望 1）', 'rc=%d' % rp)
        # ⚠ 标记走 **stderr**，程序自己的输出走 stdout。两条通道要分开断言：
        #   只在合并流里搜，闸就分不出「诊断消息」和「程序输出」哪个出了问题。
        note(MARK_POS in ep, '下毒版 stderr 含 %s' % MARK_POS)
        note(MARK_POS not in op, '下毒版 stdout **不含**该标记（诊断走 stderr）')
        note(op.strip() == '1', '下毒版 stdout 仍是程序自己的输出 "1"（未被闸吞掉）',
             '实得 %r' % op.strip())
        note(MARK_REAL not in ep.replace(MARK_POS, ''),
             '阳性标记**没有**冒充真缺陷前缀 %s' % MARK_REAL)
        note('已注册' in ep and '不是' in ep and '缺陷' in ep,
             '消息自述「已注册 opcode」且「不是缺陷的证据」（防掩盖）')

        print()
        print('-' * 78)
        print('第 2 层：阴性对照 —— 尺子不许恒真')
        print('-' * 78)
        rn, on, en = run(plain_exe, 'vm', probe)
        note(rn == 0, '未下毒版 rc=0（期望 0）', 'rc=%d' % rn)
        note(on.strip() == '1', '未下毒版 stdout == "1"', '实得 %r' % on.strip())
        note(MARK_POS not in on and MARK_POS not in en,
             '未下毒版不含 %s（否则这个标记恒真）' % MARK_POS)

        # 更强的阴性：拿门禁里的真用例跑未下毒版。上面那个探针太短，
        # 用真用例再证一次「这个标记在任何正常路径上都不出现」。
        real_eko = os.path.join(REPO, 'test', 'test_vm.eko')
        if os.path.isfile(real_eko):
            rr, orr, errr = run(plain_exe, 'vm', real_eko)
            note(MARK_POS not in orr and MARK_POS not in errr,
                 '未下毒版跑真用例 test_vm.eko 不含该标记（rc=%d）' % rr)

        print()
        print('-' * 78)
        print('第 3 层：默认构建里这段代码不存在')
        print('-' * 78)
        blob = open(plain_exe, 'rb').read()
        note(MARK_POS_B not in blob,
             '默认构建的二进制里**没有** %s 字符串（宏没默认打开）' % MARK_POS)
        pblob = open(poison_exe, 'rb').read()
        note(MARK_POS_B in pblob,
             '下毒构建的二进制里**有** %s 字符串（宏确实编进去了）' % MARK_POS)
        note(MARK_REAL.encode('utf-8') in blob,
             '真缺陷前缀 %s 在两个构建里都在（兜底闸本身没被删掉）' % MARK_REAL)

        print()
        print('=' * 78)
        print('汇总：通过 %d / %d' % (len(PASS), len(PASS) + len(FAIL)))
        for f in FAIL:
            print('  ★ 未过：%s' % f)
        if not FAIL:
            print('  ✅ 兜底闸有确定性阳性对照，且该对照**不会掩盖**真缺陷')
        else:
            print('  ⚠️ 有断言不成立 —— 兜底闸当前**无法被证明会响**')
        return 1 if FAIL else 0
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())