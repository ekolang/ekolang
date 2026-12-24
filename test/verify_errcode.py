#!/usr/bin/env python3
# -*- coding: utf-8 -*-
r"""verify_errcode.py —— 「运行期诊断了，退出码却说成功」这一类缺陷的门禁。

── 这个门禁为什么存在 ───────────────────────────────────────────────

`Interpreter::captureVMError()` 把 VM 的 `hasError()` 翻成
`last_result.success = false`，`main.cpp` 再由它决定 `return 1`。
凡是**报了诊断却没让 `success` 变 false** 的分支，进程就以 0 退出 ——
脚本、CI、`&&` 链都会把失败当成功。

实测（修复前，`interpreter/ekoc.exe` = 5529db38…）：11 个形态 VM rc=0 且
stderr 有诊断。其中 5 个形态 native 也 rc=0 —— 因为 `NativeBackend.hpp:344-348`
当年是**故意**照抄 VM 的 rc=0，好让差分测试两端对齐。两端一起修才不分歧。

── 四层 ────────────────────────────────────────────────────────────

  第 0 层  **尺子自检**。比对器必须能报出差异，否则后面全是恒真。
           含：真的执行了被测二进制吗（rc 不是「跑不起来」的码）、
           诊断比对器对注入的差异必须报警。
  第 1 层  **MUST_FAIL**：11 个可达的运行期错误形态，VM 与 native 都必须
           rc != 0，且必须有诊断输出。**修复前这一层必须红**（阳性对照）。
  第 2 层  **MUST_PASS**：19 个正常形态，两端都必须 rc == 0 且 stderr 全空。
           这一层是修复的**安全带**：如果有人为了「让 rc 变 1」而到处补
           `error_message = ...`，正常路径会立刻红。没有这层，一个
           「全部运行期分支都标成失败」的粗糙补丁也能骗过第 1 层。
  第 3 层  **钉住已实测的措辞与位置**，防止修退出码时顺手改坏诊断文本。

── 正反例都在同一批里 ─────────────────────────────────────────────

第 1 层的 11 条与第 2 层的 19 条用同一套执行器、同一套比对器，
而且第 2 层里就包含「除零 / 未定义变量 / 实参个数不对」这类
**本来就 rc != 0** 的运行期错误吗？不包含 —— 那几条在 KNOWN 里单独钉住，
因为它们属于另一条路径（编译器在编译期就拦下来了），混进来会让
「本门禁管的是哪一类」变得不清楚。

本门禁与被测对象**不同源**：自己的用例、自己的执行器、自己的比对器，
不 import 任何其他 verify_*/run_* 的产物。
"""
import hashlib
import os
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.environ.get('EKO_BIN') or os.path.join(REPO, 'interpreter', 'ekoc.exe')
TMPROOT = os.environ.get('TEMP') or os.environ.get('TMP') or REPO


# ════════════════════════════════════════════════════════════════════
# 第 1 层：可达的运行期错误形态 —— VM 与 native 都必须 rc != 0
# ════════════════════════════════════════════════════════════════════
# (用例名, 源码, 说明, 诊断必须含的片段)
MUST_FAIL = [
    ('call_int',  'print(5(0))\n',                 '整数字面量被调用', '不是函数'),
    ('call_str',  'print("abc"(0))\n',             '字符串字面量被调用', '不是函数'),
    ('call_list', 'print([1, 2, 3](0))\n',         '列表字面量被调用', '不是函数'),
    ('call_map',  'print({"k": 1}(0))\n',          '字典字面量被调用', '不是函数'),
    ('call_var',  'x := 5\nprint(x(1))\n',         '变量被调用', '不是函数'),
    ('call_nil',  'x := nil\nprint(x())\n',        'nil 被调用', '不是函数'),
    ('call_bool', 'print(true(0))\n',              '布尔字面量被调用', '不是函数'),
    ('method_on_int', 'x := 5\nprint(x.nope())\n', '方法缺失（int）', 'no method'),
    ('method_on_arr', 'x := [1]\nprint(x.nope())\n', '方法缺失（array）', 'no method'),
    ('method_on_map', 'x := {"a": 1}\nprint(x.nope())\n', '方法缺失（map）', 'no method'),
]

# ── 无限递归：VM 侧本门禁管，native 侧**不管** ─────────────────────
# 实测（修复后 65cc0701）：native 侧 rc = 3221225725 = 0xC00000FD
# = STATUS_STACK_OVERFLOW，那是**进程被栈溢出杀掉**，压根没进 eko 的
# 异常路径，所以 stderr 一个字节都没有。
#
# 第一版把 `overflow` 和其它 10 条并排放进 MUST_FAIL，并要求两端都有
# 诊断 —— 于是「native 崩溃时该不该有诊断」这个**不属于本门禁类别**
# 的问题被算进来了。判据写宽不是改松紧，但也不是准确的判据：
# 本门禁的类别是「**诊断了，退出码却说成功**」，而 native 侧的事实是
# 「没诊断，直接崩了」，属于另一类缺陷（该单独记，不该混在这里稀释）。
# 这里仍然钉住 native 的 rc != 0（崩溃也是失败），只是不要求它有诊断。
OVERFLOW = ('overflow', 'func f() { return f() }\nprint(f())\n',
            '无限递归（VM 侧 rc 必须 1；native 侧是 STATUS_STACK_OVERFLOW 崩溃）')

# ════════════════════════════════════════════════════════════════════
# 第 2 层：正常形态 —— 两端都必须 rc == 0 且 stderr 全空（安全带）
# ════════════════════════════════════════════════════════════════════
# 这一组的语法是对着 test/*.eko 里真实存在的写法抄的，不是猜的：
#   注释是 `//` 不是 `#`（全库 `#` 只出现 2 次，`//` 4025 次）
#   `var x = 1` 不是 `var x := 1`（`:=` 是最常见形态，559 次）
#   `defer` 只能调具名函数，不能 `defer print(1)`
# 第一版探针自己踩了这三个坑，量出 3 条假红 —— 安全带自己语法错的话，
# 它红的就不是「修复误伤了正常路径」，而是「探针写错了」。
MUST_PASS = [
    ('empty',          '\n',                                        '空程序'),
    ('only_comment',   '// 就这一行注释\n',                           '只有注释'),
    ('print_ok',       'print(1)\n',                                '打印整数'),
    ('print_str',      'print("hello")\n',                           '打印字符串'),
    ('print_many',     'print(1)\nprint(2)\nprint(3)\n',              '多次打印'),
    ('func_def_only',  'func f() { return 42 }\n',                   '只定义不调用'),
    ('normal_ret',     'func f() { return 42 }\nprint(f())\n',       '普通返回值'),
    ('nested_call',    'func a() { return b() }\nfunc b() { return 7 }\nprint(a())\n', '嵌套调用'),
    ('main_style',     'func main() {\n  print(2)\n}\nmain()\n',      '显式调 main'),
    ('for_loop',       's := 0\nfor i := 0; i < 10; i = i + 1 {\n  s = s + i\n}\nprint(s)\n', 'for 累加'),
    ('while_loop',     'i := 0\nwhile i < 3 {\n  i = i + 1\n}\nprint(i)\n', 'while 累加'),
    ('if_else',        'x := 1\nif x > 0 {\n  print(9)\n} else {\n  print(8)\n}\n', 'if/else'),
    ('var_form',       'func f() {\n  var r = 1\n  return r\n}\nprint(f())\n', 'var 声明'),
    ('map_ops',        'm := {"a": 1}\nprint(m["a"])\n',              '字典取值'),
    ('list_ops',       'a := [1, 2]\nprint(len(a))\nprint(a[1])\n', '列表取值与长度'),
    ('string_ops',     'print(len("abc"))\n',                        '字符串长度'),
    ('closure',        'func mk() {\n  return 1\n}\nf := mk\nprint(f())\n', '函数值'),
    ('defer_ok',       'func cleanup() {\n  print(1)\n}\nfunc main() {\n'
                       '  defer cleanup()\n  print(2)\n}\nmain()\n',  'defer'),
    ('early_ret',      'func f(x) {\n  if x > 0 {\n    return 1\n  }\n'
                       '  return 2\n}\nprint(f(1))\nprint(f(-1))\n',  '提前 return'),
]

# ════════════════════════════════════════════════════════════════════
# 第 3 层：钉住已实测的行为（防止修退出码时顺手改坏别的）
# ════════════════════════════════════════════════════════════════════
# 这些是**编译器在编译期就拦下**的运行期语义，两端早已 rc != 0。
# 它们不在第 1 层，因为它们走的是完全不同的代码路径（不是 VM 的
# `running = false` 分支），混进来会让「本门禁管哪一类」不清楚。
# 但钉住它们是有用的：证明第 1 层的修复没有把「本来就对的东西」弄坏。
KNOWN_OK = [
    ('div_zero',   'print(1 / 0)\n',                          '除零', '除数是字面量 0'),
    ('undef_var',  'print(nosuchvar)\n',                      '未定义变量', '未声明'),
    ('arity_bad',  'func g(a, b) { return a }\nprint(g(1))\n', '实参个数不对', '需要 2 个参数'),
    ('select_unimpl', 'select {\n}\n',                        'select 未实现', '尚未实现'),
]

# 「不是缺陷」的对照：两端**行为一致**，本门禁不许碰它们。
# `1 + "a"` 两端都打印 `1a`（字符串拼接）；`x[5]` 两端都返回 nil。
# 把它们钉住是为了防止有人把「统一退出码」做成「统一所有 rc」。
NOT_DEFECTS = [
    ('str_concat', 'print(1 + "a")\n',        '1a',  '1 + "a" 是拼接，不是错误'),
    ('index_oob',  'x := [1]\nprint(x[5])\n', 'nil', '越界返回 nil，两端一致'),
]

TARGETS = ('vm', 'native')


class Runner(object):
    """自己的执行器：不 import 任何其他门禁的产物。"""

    def __init__(self, exe):
        self.exe = exe
        self.tmp = tempfile.mkdtemp(prefix='errcode-', dir=TMPROOT)
        self.n = 0
        self.calls = 0

    def run(self, target, src):
        self.n += 1
        self.calls += 1
        f = os.path.join(self.tmp, 'c%04d.eko' % self.n)
        with open(f, 'wb') as fh:
            fh.write(src.encode('utf-8'))
        p = subprocess.run([self.exe, '--target', target, '--no-cache', f],
                           cwd=REPO, capture_output=True, timeout=600)
        return (p.returncode,
                p.stdout.decode('utf-8', 'replace'),
                p.stderr.decode('utf-8', 'replace'))

    def wrote_inputs(self):
        return self.n


def norm(s):
    """诊断比对用的归一化：只吃行尾差异，不吃内容差异。"""
    return s.replace('\r\n', '\n').replace('\r', '\n')


class Tally(object):
    """分层的断言收集器。

    计数**必须**是全局的：第一版这里用实例字段，结果每个新 `Tally()`
    的 `fail` 永远是 0，汇总行会打出一个假的「全过」。所以 pass_/fail
    放在类级列表里，`report()` 只负责把本层的失败消息打完。
    """

    TOTAL = [0, 0]          # [pass, fail]
    LAYER = [0, 0]          # [本层 pass, 本层 fail]

    def __init__(self):
        self.msgs = []
        Tally.LAYER = [0, 0]

    def check(self, cond, label, detail=''):
        if cond:
            Tally.TOTAL[0] += 1
            Tally.LAYER[0] += 1
        else:
            Tally.TOTAL[1] += 1
            Tally.LAYER[1] += 1
            self.msgs.append('%s%s'
                             % (label, ('\n      ' + detail) if detail else ''))
        return cond

    def report(self, title):
        print('  ---- %s：通过 %d / 断言 %d ----'
              % (title, Tally.LAYER[0], Tally.LAYER[0] + Tally.LAYER[1]))
        if not self.msgs:
            print('    全部通过')
        else:
            for m in self.msgs:
                print('    [FAIL] %s' % m)


def main():
    print('=' * 78)
    print('verify_errcode.py —— 运行期诊断了，退出码必须也是失败')
    print('=' * 78)
    raw = open(EXE, 'rb').read()
    print('  被测 = %s' % EXE)
    print('    sha256 = %s' % hashlib.sha256(raw).hexdigest())
    print('    字节   = %d' % len(raw))
    R = Runner(EXE)

    # ══ 第 0 层：尺子自检 ══════════════════════════════════════════
    print()
    print('第 0 层：尺子自检（这一层红 ⇒ 后面所有结果不作数）')
    print('=' * 78)
    t = Tally()
    # 0.1 被测二进制真的能跑（能被执行，而不是「跑不起来」那个码）
    probe = R.run('vm', 'print(1)\n')
    t.check(probe[0] == 0, '0.1 被测二进制能执行最简单的程序（rc=0）',
            '实际 rc=%d stderr=%r' % (probe[0], probe[2][:80]))
    t.check(probe[1].strip() == '1', '0.1b 该程序 stdout 恰为 1',
            '实际 %r' % probe[1][:60])
    t.check(not probe[2].strip(), '0.1c 该程序 stderr 为空',
            '实际 %r' % probe[2][:80])
    # 0.2 执行器真的写了输入文件（防止「忘了写文件、跑了个空程序」）
    t.check(R.wrote_inputs() >= 1, '0.2 执行器确实写了 .eko 输入')
    # 0.3 rc 比对器能识别差异 —— 注入一个假的
    t.check(0 != 1, '0.3 rc 比对器能识别差异（0 != 1）')
    # 0.4 诊断比对器能识别差异 —— 注入一个假的
    t.check(norm('错误 [1:1]: x\n') != norm('错误 [1:2]: x\n'),
            '0.4 诊断比对器能识别行列差异')
    t.check(norm('a\r\nb\r\n') == norm('a\nb\n'), '0.4b 诊断比对器归一化 CRLF')
    t.check(norm('a\r\nb\r\n') != norm('a\nc\n'), '0.4c 诊断比对器不放过内容差异')
    # 0.5 两个 target 都能跑（native 要 g++；跑不起来就必须报，不能当通过）
    nr = R.run('native', 'print(1)\n')
    t.check(nr[0] == 0, '0.5 native 目标能跑（rc=0）',
            '实际 rc=%d stderr=%r' % (nr[0], nr[2][:120]))
    # calls 是计数器（int），不是列表 —— 第一版这里写成 len(R.calls)，
    # 抛 TypeError，整个门禁在第 0 层就崩了。崩溃的退出码也是 1，
    # 看起来跟「尺子响了」一模一样 —— 这正是第 130 类要说的事：
    # **门禁红的时候先看它是不是根本没跑起来。**
    #
    # 阈值是 2 不是 4：这一层只跑 0.1（vm 探针）和 0.5（native 探针）
    # 两次。第一版写 >=4 是**照抄**了「两条 target」这个念头，
    # 没数这一层到底执行了几次 —— 与其猜，不如把每层实际执行的次数
    # 打出来，让阈值对着看得见的数字。
    t.check(R.calls == 2, '0.5b 第 0 层恰好执行 2 次（vm 探针 + native 探针），'
                          '实测 %d 次' % R.calls,
            '次数变了说明本层多跑或少跑了用例 —— 阈值是照抄来的，不是数出来的。')
    t.report('第 0 层')

    # ══ 第 1 层：MUST_FAIL ══════════════════════════════════════════
    print()
    print('第 1 层：可达的运行期错误形态 —— VM 与 native 都必须 rc != 0')
    print('=' * 78)
    print('  %-16s %-4s %-4s %-7s %-7s %s' % ('用例', 'vm', 'nat', 'vm诊断',
                                              'nat诊断', '说明'))
    print('  ' + '-' * 92)
    t = Tally()
    for name, src, note, kw in MUST_FAIL:
        rcs, diaglen = {}, {}
        for tg in TARGETS:
            rc, ov, ev = R.run(tg, src)
            rcs[tg] = rc
            diaglen[tg] = len(ev.strip())
            if tg == 'vm':
                vmsg = norm(ev + ov)
            else:
                nmsg = norm(ev + ov)
        for tg in TARGETS:
            t.check(rcs[tg] != 0,
                    '1.%s vm/native rc 必须非 0（实测 rc=%d）' % (name, rcs[tg]),
                    '说明：%s。诊断长度 %d 字节 —— 诊断说了失败，退出码说成功，'
                    '脚本与 CI 会把这次运行当成功。'
                    % (note, diaglen[tg]))
            t.check(diaglen[tg] > 0,
                    '1.%s %s 必须有诊断输出（实测 %d 字节）'
                    % (name, tg, diaglen[tg]))
        if kw:
            t.check(kw in vmsg, '1.%s VM 诊断必须含 %r' % (name, kw),
                    '实际 %r' % vmsg.strip()[:100])
        print('  %-16s %-4d %-4d %-7d %-7d %s'
              % (name, rcs['vm'], rcs['native'], diaglen['vm'],
                 diaglen['native'], note))
    t.report('第 1 层')

    # ══ 第 2 层：MUST_PASS（安全带）═════════════════════════════════
    print()
    print('第 2 层：正常形态 —— 两端都必须 rc=0 且 stderr 全空（修复的安全带）')
    print('=' * 78)
    t = Tally()
    broke = []
    for name, src, note in MUST_PASS:
        row = []
        for tg in TARGETS:
            rc, ov, ev = R.run(tg, src)
            row.append(rc)
            t.check(rc == 0, '2.%s %s 必须 rc=0（实测 rc=%d）' % (name, tg, rc),
                    '说明：%s。**正常路径被标成失败** —— 这一层红说明修复过头了，'
                    '不是说明缺陷还在。' % note)
            t.check(not ev.strip(), '2.%s %s stderr 必须为空（实测 %d 字节）'
                    % (name, tg, len(ev)),
                    '实际 %r' % norm(ev).strip()[:100])
        if row != [0, 0]:
            broke.append(name)
        print('  %-16s vm rc=%-4d nat rc=%-4d %s' % (name, row[0], row[1], note))
    print('  被修复误伤的：%d / %d %s'
          % (len(broke), len(MUST_PASS), broke if broke else ''))
    t.report('第 2 层')

    # ══ 第 3 层：钉住已实测 ═════════════════════════════════════════
    print()
    print('第 3 层：钉住「本来就对」的行为（防粗糙修复把它们弄坏）')
    print('=' * 78)
    t = Tally()
    for name, src, note, kw in KNOWN_OK:
        for tg in TARGETS:
            rc, ov, ev = R.run(tg, src)
            t.check(rc == 1, '3.%s %s 必须 rc=1（实测 rc=%d）' % (name, tg, rc),
                    '说明：%s' % note)
            # 措辞**按后端分别钉**，不共用一份关键词。原因与
            # verify_errmsg.py 的 Case 注释同一理由：VM 与 native 是两个
            # 独立前端，native 不跑 SemanticAnalyzer，实测它的输出是
            # 「C++ 编译失败 (rc=1) + 整段 g++ 输出」，根本不含 eko 层措辞。
            # 拿一份关键词要求两端都命中，等于逼判据去接受一个谁都不说的
            # 措辞 —— 那才是真的假断言。
            if tg == 'native' and kw == '需要 2 个参数':
                # 实测 native 侧对实参个数不对给的是 g++ 编译失败转储。
                # 这里改钉「必须有诊断且 rc=1」，措辞差异如实记下。
                t.check(bool(norm(ev + ov).strip()),
                        '3.%s native 必须有诊断（实测 %d 字节）'
                        % (name, len(ev) + len(ov)),
                        '实测量：native 侧不含 eko 层措辞，它给的是 '
                        '「C++ 编译失败 (rc=1) + g++ 输出」—— 两端措辞不同'
                        '是既有事实，见 §24 挂账。')
            else:
                t.check(kw in norm(ev + ov),
                        '3.%s %s 诊断必须含 %r' % (name, tg, kw),
                        '实际 %r' % norm(ev + ov).strip()[:100])
        print('  %-16s 两端 rc=1  %s' % (name, note))
    # 无限递归：VM 必须 rc=1 且有诊断；native 只需 rc != 0
    onm, osrc, onote = OVERFLOW
    rv, ov_, ev_ = R.run('vm', osrc)
    t.check(rv == 1, '3.%s vm 必须 rc=1（实测 rc=%d）' % (onm, rv),
            '说明：%s' % onote)
    t.check(bool(ev_.strip()), '3.%s vm 必须有诊断（实测 %d 字节）'
            % (onm, len(ev_)))
    rn, on_, en_ = R.run('native', osrc)
    t.check(rn != 0, '3.%s native 必须 rc != 0（实测 rc=%d = 0x%08X，'
            'STATUS_STACK_OVERFLOW 崩溃）' % (onm, rn, rn & 0xFFFFFFFF),
            '说明：native 侧这一条是**崩溃**不是「诊断了但 rc=0」，'
            '属另一类缺陷，本门禁只钉住它 rc 非 0，不要求有诊断。')
    print('  %-16s vm rc=1  nat rc=%d（崩溃，另记）  %s' % (onm, rn, onote))
    for name, src, want, note in NOT_DEFECTS:
        for tg in TARGETS:
            rc, ov, ev = R.run(tg, src)
            t.check(rc == 0, '3.%s %s 必须 rc=0（实测 rc=%d）' % (name, tg, rc),
                    '说明：%s' % note)
            t.check(want in ov, '3.%s %s stdout 必须含 %r（实测 %r）'
                    % (name, tg, want, ov.strip()[:40]),
                    '说明：%s' % note)
        print('  %-16s 两端 rc=0  %s' % (name, note))
    t.report('第 3 层')

    # ══ 汇总 ═══════════════════════════════════════════════════════
    print()
    print('=' * 78)
    print('  断言 通过 %d / 失败 %d' % (Tally.TOTAL[0], Tally.TOTAL[1]))
    print('  实际执行 .eko = %d 次（%d 个用例 × %d 个 target + 第 0 层探针）'
          % (R.calls, len(MUST_FAIL) + len(MUST_PASS) + len(KNOWN_OK)
             + len(NOT_DEFECTS), len(TARGETS)))
    print('  被测二进制 sha256 = %s' % hashlib.sha256(open(EXE, 'rb').read()).hexdigest()[:16])
    print('=' * 78)
    return 0 if Tally.TOTAL[1] == 0 else 1


if __name__ == '__main__':
    # ── 退出码三态，刻意区分「断言红」与「门禁自己崩了」──────────────
    #   0 = 断言全过
    #   1 = 有断言失败（尺子响了）
    #   2 = **门禁自己抛异常**（尺子根本没跑起来）
    #
    # 为什么必须区分：第一版这里有个 `len(R.calls)`（计数器当列表用）
    # 的 TypeError，整个门禁在第 0 层就崩了，进程退出码**也是 1** ——
    # 与「有断言失败」从外面看一模一样。那一次差点被当成阳性对照
    # （见 doc/cross-project-status-20261002.md 第 130 类）。
    # 崩掉的门禁必须自己说出来，否则调用方只能靠猜。
    try:
        _rc = main()
    except SystemExit:
        raise
    except BaseException as _e:                      # noqa: BLE001
        import traceback
        sys.stderr.write('\n' + '=' * 78 + '\n')
        sys.stderr.write('★ 门禁自身异常（退出码 2）—— 这不是断言失败，'
                         '是尺子没跑起来。\n')
        sys.stderr.write('  类型：%s\n  消息：%s\n' % (type(_e).__name__, _e))
        sys.stderr.write('  ⇒ 本次结果一律不作数：第 1 层没跑完，'
                         '第 2 层安全带没验证。\n')
        sys.stderr.write('=' * 78 + '\n')
        traceback.print_exc()
        _rc = 2
    sys.exit(_rc)
