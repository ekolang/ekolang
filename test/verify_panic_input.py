#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
panic() / input() / recover() 的行为校验器。

为什么需要单独一个脚本，而不是 golden 文件
-------------------------------------------
这三个特性和普通用例不是一类东西：

  * ``panic`` 正确行为就是**非零退出**。而 run_all_expected.py 的判定是
    「rc == 0 且 stdout 与 golden 逐字节相同」—— 一个正确 panic 的程序
    永远不可能通过那套机制。把它塞进 golden 只会诱使人把错误行为存成规范。

  * ``panic`` 的关键信息在 **stderr**（``panic: <值>``），而 run_all_expected
    只比对 stdout。

  * ``input`` 需要 **stdin**。run_all_expected 不喂 stdin，所以任何用到
    ``input`` 的程序在那里会读到 EOF，测的是「EOF 分支」而不是「读入分支」。

所以这里改成**断言式校验**：每个用例写死「期望 rc」「期望 stderr 含什么」
「期望 stdout 含什么」，期望值来自 `docs/语言技术文档.md` 的语义定义和
语言本身的常识，不是跑一遍抓下来存进去的。

用法::

    python test\\verify_panic_input.py                # VM
    python test\\verify_panic_input.py --target native
    python test\\verify_panic_input.py --target both

退出码 0 = 全部符合断言；1 = 有断言失败。
"""
import argparse
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# 支持 EKO_BIN 环境变量（与 run_all_expected.py 同一约定）：并行改 VM 时
# 用私有构建跑本脚本，不去碰共享的 interpreter\ekoc.exe。
EKOC = os.environ.get("EKO_BIN", os.path.join(ROOT, "interpreter", "ekoc.exe"))
SCRATCH = os.path.join(ROOT, "test", "_vpi_scratch")

# 诊断信息统一前缀（ekoc 的错误行形如「错误 [1:7]: ...」或
# 「[1:7] 语法错误: ...」）。断言时只查关键词，不查前缀。
ERR = "err"
OUT = "out"


class Case:
    """一个校验用例。

    src      源文件内容
    stdin    喂给子进程的输入（None = 不喂，用空）
    vm_rc    VM 侧期望退出码；None = 不约束（只约束另外两项）
    nat_rc   native 侧期望退出码
    out_has  stdout 必须全部包含的片段
    out_not  stdout 必须全部**不**包含的片段
    err_has  stderr 必须全部包含的片段
    err_not  stderr 必须全部**不**包含的片段
    note     说清这条断言在钉什么
    """

    def __init__(self, tag, src, stdin=None, vm_rc=None, nat_rc=None,
                 out_has=(), out_not=(), err_has=(), err_not=(), note="",
                 extra=()):
        self.tag = tag
        self.src = src
        self.stdin = stdin
        self.extra = list(extra)
        self.vm_rc = vm_rc
        self.nat_rc = nat_rc
        self.out_has = list(out_has)
        self.out_not = list(out_not)
        self.err_has = list(err_has)
        self.err_not = list(err_not)
        self.note = note


CASES = [
    # ================= panic：值可以是任意类型 =================
    #
    # ✅ 2026-09-30 已修复：native 侧 panic 原本**完全没有实现** ——
    # NativeBackend 不认识 panic 这个名字，原样吐出 `panic(...)`，而
    # eko_runtime.h 里也没有 panic 定义，g++ 报
    # `'panic' was not declared in this scope`（即 P0-1）。
    # 现在 NativeBackend 把 `panic` 映射到 `eko_panic`，并且生成代码的
    # `catch (const EkoPanic&)` 分支 `return 1`。
    #
    # 于是下面所有 nat_rc 都从 COMPILE-FAIL 改成与 vm_rc 相同。**这不是把断言
    # 改松**：nat_rc 一旦是整数，check() 就同时校验 stdout / stderr，
    # 于是「native 的 panic 与 VM 一致」这件事从此被这 10 条断言自动盯住，
    # 任何一侧改了 panic 格式都会红。COMPILE-FAIL 反而是弱断言（只看 rc）。
    Case("panic_str",
         'print("A")\npanic("boom")\nprint("B")\n',
         vm_rc=1, nat_rc=1,
         out_has=["A"], out_not=["B"],
         err_has=["panic: boom"],
         note="字符串值原样出现在 stderr；panic 之后的 B 不执行。"
              "native 侧已与 VM 逐字节一致：`错误 [0:0]: panic: boom` + rc=1"),
    Case("panic_int", 'panic(42)\n', vm_rc=1, nat_rc=1,
         err_has=["panic: 42"], note="整数值不带引号"),
    Case("panic_float", 'panic(3.5)\n', vm_rc=1, nat_rc=1,
         err_has=["panic: 3.5"], note="浮点值"),
    Case("panic_bool", 'panic(true)\n', vm_rc=1, nat_rc=1,
         err_has=["panic: true"], note="布尔值"),
    Case("panic_map", 'panic({"code": 1})\n', vm_rc=1, nat_rc=1,
         err_has=["panic:", "code: 1"],
         note="map 值按 map 的打印格式，不要求括号外的引号。"
              "（这一条同时证明 eko_to_string 与 VM 的 valueToString 对 map 一致）"),
    Case("panic_array", 'panic([1, 2])\n', vm_rc=1, nat_rc=1,
         err_has=["panic:", "1, 2"], note="数组值"),

    # ================= panic：确实终止、且不跑 defer =================
    Case("panic_halts_loop",
         'var i = 0\nwhile (i < 5) {\n'
         '    if (i == 2) { panic("stop") }\n'
         '    print(i)\n'
         '    i = i + 1\n'
         '}\nprint("after")\n',
         vm_rc=1, nat_rc=1,
         out_has=["0", "1"], out_not=["2", "3", "4", "after"],
         err_has=["panic: stop"],
         note="循环里 panic：i==2 时先 panic 再 print，所以只打印到 1；"
              "循环外的 after 也不打印"),
    Case("panic_in_func",
         'func die() {\n    panic("in func")\n}\n'
         'print("call")\ndie()\nprint("after")\n',
         vm_rc=1, nat_rc=1,
         out_has=["call"], out_not=["after"],
         err_has=["panic: in func"],
         note="函数内 panic 一样终止整个程序，不是只终止那个函数"),
    Case("panic_no_defer",
         'func boom() {\n    print("boom body")\n    panic("x")\n}\n'
         'func cleanup() {\n    print("CLEANUP RAN")\n}\n'
         'func main() {\n    defer cleanup()\n    boom()\n}\n'
         'main()\n',
         vm_rc=1, nat_rc=1,
         out_has=["boom body"], out_not=["after"],
         err_has=["panic: x"],
         note="**2026-10-17 缺陷 #10 修复，语义翻转**：原断言 out_not="
              "[\"CLEANUP RAN\"] 钉的是「panic 不执行 defer」——那正是"
              "缺陷本身。现在 VM 侧 panic 沿调用栈展开、把已注册的 defer 按"
              " LIFO 跑完（与 Go 一致），所以这里改钉「panic 之后正常"
              "流程不再继续」（after 不出现）；defer 确实跑了这一点由下面"
              " panic_defers_lifo_vm 用 out_has 直接钉住。⚠ 两端分叉："
              "native 侧 panic 仍不执行 defer（eko_panic 抛 C++ 异常，"
              "eko_runtime.h 没有为 defer 配套展开），本条与其他跨端断言"
              "只能共同钉住 stdout 中两侧都有的部分。"),
    Case("panic_defers_lifo_vm",
         'func c1() { print("D1") }\nfunc c2() { print("D2") }\n'
         'func deep() {\n    defer c2()\n    print("deep")\n    panic("boom")\n}\n'
         'func main() {\n    defer c1()\n    deep()\n}\nmain()\n',
         vm_rc=1, nat_rc=None,
         out_has=["deep", "D2", "D1"],
         err_has=["panic: boom"],
         note="**#10 修复的正面断言（只跑 --target vm）**：panic 逐层展开，"
              "内层帧（deep 的 D2）先于外层帧（main 的 D1），rc=1。"
              "nat_rc=None 只约束 VM；native 侧 panic 仍不跑 defer，"
              "--target native 下这条在 out_has 上红属于预期（分叉提醒）。"
              "行序无法用「包含片段」直接表达，由 panic_defers_order_vm 补钉。"),
    Case("panic_defers_order_vm",
         'func c1() { print("D1") }\nfunc c2() { print("D2") }\n'
         'func deep() {\n    defer c2()\n    print("deep")\n    panic("boom")\n}\n'
         'func main() {\n    defer c1()\n    deep()\n}\nmain()\n',
         vm_rc=1, nat_rc=None,
         out_has=["deep\nD2\nD1"],
         err_has=["panic: boom"],
         note="与上一条同一程序，用整段「deep\\nD2\\nD1」钉死**行序**："
              "内层帧的 defer 先于外层帧的 defer（2026-10-17 一次实测回归："
              "循环次序写对之前实测输出 deep/D1/D2，已经翻转过一次）。"),

    # ================= panic：空参 = panic(nil) =================
    #
    # ✅ 2026-09-30 已修复。此前 `panic()` 在**两侧都是静默无操作**：不报错、
    # 不终止、继续往下跑。成因在 Compiler.hpp —— panic 分支写的是
    # `name == "panic" && argRegs.size() >= 1`，空参于是落到整条 if-else 链
    # 末尾的「未知内置函数，生成 nil」，作为语句那条 nil 什么都不做。
    #
    # （我一度以为修它要动 op_panic 的发射条件、不在本轮权限内，**那是错的**：
    # 发射条件就在 Compiler.hpp，是本轮自己的文件。）
    #
    # 这条静默与**本文件下方** ekoMathArity 那段注释写明的原则直接冲突：
    # 「实参个数不符必须报出来，不能静默降级成 nil，错误要到几千行之后才炸
    # 出来」。panic 静默更糟 —— 连「出错了」这个信号都不给。
    Case("panic_no_arg",
         'print("A")\npanic()\nprint("B")\n',
         vm_rc=1, nat_rc=1,
         out_has=["A"], out_not=["B"],
         err_has=["panic: nil"],
         note="空参 = `panic(nil)`，与 Go 一致：**仍然终止**，退出码 1。"
              "两侧文案同为 `错误 [0:0]: panic: nil`"),

    # ============ 运行期错误（非 panic）同样不跑 defer ============
    # 与 panic_no_defer 同源：native 抛 C++ 异常必然栈展开，于是
    # eko_defer_stack 的析构函数被调用、defer 跑起来；而 VM 是
    # `running = false; return 0`，不展开、不跑。已用 eko_panicking() 标记
    # 在每个运行期错误抛出点置位来对齐。
    Case("runtime_err_no_defer",
         'func cleanup() {\n    print("CLEANUP RAN")\n}\n'
         'func main() {\n    defer cleanup()\n    print("body")\n'
         '    x := {"a": 1}\n    y := x.NoSuchMethod()\n'
         '    print("unreachable")\n}\nmain()\n',
         vm_rc=1, nat_rc=1,
         out_has=["body"], out_not=["CLEANUP RAN", "unreachable"],
         err_has=["no method", "NoSuchMethod"],
         note="方法找不到这类**非 panic** 的运行期错误，defer 同样不跑。"
              "｜2026-10-06 rc 由 0 改为 1：原文这里写的是「注意退出码是 0 "
              "而不是 1 —— 非 panic 的运行期错误两端都是 0，这与 panic 的 1 "
              "是两回事」。那句话描述的是**同一个缺陷**（诊断打了、退出码说成功），"
              "本轮两端都修成 1 了。**defer 不跑的行为没变**（out_not 两条"
              "仍然钉住）—— 那是本用例真正要守的不变量，rc 只是顺带被修正。"
              "若哪天把 rc 改回 0，本用例仍会在 rc 上红，不会静默。"),

    # ================= input：只有一个形态真的可用 =================
    #
    # 编译器（Compiler.hpp:2509 parseInputStatement）**实现了** `input <目标>`
    # 这个形态，但 SemanticAnalyzer 不认 —— 它扫到 `input name` 时把 `name`
    # 当成未声明变量报错。所以默认路径下这个形态是死的，只有 --skip-semantic
    # 才通。两条用例分别钉住「默认不通」和「跳过语义分析就通」，
    # 语义守卫一旦被补上，第一条会失败 —— 那时该改的是这一条，不是回归。
    Case("input_stmt_target_blocked",
         'input name\nprint("name=", name)\n',
         stdin="alice\n",
         vm_rc=1, nat_rc="COMPILE-FAIL",
         out_not=["name= alice"],
         err_has=["未声明"],
         note="**实测缺陷**：`input <目标>` 被 SemanticAnalyzer 拦下，"
              "报 `变量 'name' 未声明` —— 目标变量是 input 自己"
              "声明的，分析器却当它不存在"),

    Case("input_stmt_target",
         'input name\nprint("name=", name)\n',
         stdin="alice\n",
         vm_rc=0, nat_rc="COMPILE-FAIL",
         out_has=["name= alice"],
         extra=["--skip-semantic"],
         note="VM 加 `--skip-semantic` 就通了 → 证明**VM 编译器侧是好的，"
              "是语义守卫没配套**。但 native 侧即使跳过语义分析仍编不过"
              "（g++: 'name' was not declared）→ 生成器没声明目标变量。"
              "这是**两个独立缺口**，不是同一个"),

    Case("input_stmt_target_twice",
         'input a\ninput b\nprint("a+b=", a + b)\n',
         stdin="ab\ncd\n",
         vm_rc=0, nat_rc="COMPILE-FAIL",
         out_has=["a+b= abcd"],
         extra=["--skip-semantic"],
         note="连续两次 input，各自读到各自那一行（不是都读第一行）"),
    Case("input_stmt_global",
         'input g\nprint("g=", g)\n',
         stdin="eve\n",
         vm_rc=0, nat_rc="COMPILE-FAIL",
         out_has=["g= eve"],
         extra=["--skip-semantic"],
         note="全局作用域下的 input 目标变量"),
    Case("input_stmt_in_func",
         'func ask() {\n    input who\n    return who\n}\nprint("got", ask())\n',
         stdin="dave\n",
         vm_rc=0, nat_rc="COMPILE-FAIL",
         out_has=["got dave"],
         extra=["--skip-semantic"],
         note="函数内的 input 目标变量。native 侧同样缺变量声明"),

    Case("input_stmt_prompt",
         'input("who? ")\nprint("done")\n',
         stdin="bob\n",
         vm_rc=0, nat_rc="COMPILE-FAIL",
         out_has=["done"],
         note="`input(\"提示语\")` 语句形态：VM 认，**native 编译不过** —— "
              "生成 `eko_input(EkoValue)`，而 runtime 里只有 "
              "`eko_input()` 和 `eko_input(const std::string&)`。"
              "P0：native 的 prompt 形态缺一条重载"),

    Case("input_bare_ignored",
         'input()\nprint("after bare")\n',
         stdin="one\ntwo\n",
         vm_rc=0, nat_rc=0,
         out_has=["after bare"],
         note="`input()` 裸语句：读了一行**然后丢掉**。"
              "能用但没法拿到值 —— 值被存进了一个没人引用的临时寄存器"),

    # ---- 表达式形态：两侧都不认，--skip-semantic 也救不回来 ----
    Case("input_expr_var",
         'var s = input()\nprint("got:", s)\n',
         stdin="hello\n",
         vm_rc=1, nat_rc=1,
         out_not=["got:"],
         err_has=["input"],
         note="**实测缺陷**：表达式形态 `input()` 两侧后端都不认 —— "
              "VM 报「未声明标识符 'input'」，native 报「表达式形式不支持」。"
              "文档「IO | print、input 可用」未说明只有语句形态能用"),
    Case("input_expr_var_skip",
         'var s = input()\nprint("got:", s)\n',
         stdin="hello\n",
         vm_rc=1,
         out_not=["got:"],
         err_has=["input"],
         extra=["--skip-semantic"],
         note="加 `--skip-semantic` 仍然不通 → 表达式形态是**真没实现**，"
              "不是守卫挡错。跟上一条对照才看得出这个区别"),

    # ================= recover：文档称不可用，实测确实不可用 =================
    Case("recover_bare",
         'recover()\n',
         vm_rc=1, nat_rc="COMPILE-FAIL",
         # 诊断原文是「recover() 尚不可用：…」，注意「尚」不是「暂」。
         # 这里只断言到「recover()」和「不可用」，避免被措辞改动误伤。
         err_has=["recover()", "不可用"],
         err_not=["未声明"],
         note="文档「recover() 不可用」**核实为正确**。VM 给出明确诊断；"
              "native 侧不是明确诊断，是生成的 C++ 里出现裸 `recover()` "
              "导致 g++ 报未声明"),
    Case("recover_in_defer",
         'func f() {\n    recover()\n}\ndefer f()\nprint("ok")\n',
         vm_rc=1, nat_rc="COMPILE-FAIL",
         out_not=["ok"],
         err_has=["recover()", "不可用"],
         note="defer 里调 recover 同样被拒。**特别注意**：这条"
              "「本该是 recover 的唯一合法位置」都不让用，"
              "所以 panic/recover 这套在 eko 上目前完全没有落点"),
    Case("recover_skip_semantic",
         'func f() {\n    recover()\n}\ndefer f()\nprint("ok")\n',
         vm_rc=1,
         extra=["--skip-semantic"],
         note="加 `--skip-semantic` 后编译器自己拦（Compiler.hpp:1065），"
              "说明「不可用」是**编译器里主动诊断**的，"
              "不是靠语义分析碰巧拦住的 —— 这个诊断是刻意加的"),
]


def run_case(case, target):
    os.makedirs(SCRATCH, exist_ok=True)
    path = os.path.join(SCRATCH, case.tag + ".eko")
    with open(path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(case.src)
    args = [EKOC, "--no-cache"] + case.extra
    if target == "native":
        args.insert(1, "--target=native")
    args.append(path)
    try:
        p = subprocess.run(args, capture_output=True, timeout=400, cwd=ROOT,
                           input=(case.stdin or "").encode("utf-8"))
        out = (p.stdout or b"").decode("utf-8", "replace").replace("\r\n", "\n")
        err = (p.stderr or b"").decode("utf-8", "replace").replace("\r\n", "\n")
        rc = p.returncode
    except subprocess.TimeoutExpired:
        out, err, rc = "", "", "TIMEOUT"
    finally:
        try:
            os.remove(path)
        except OSError:
            pass
    # 生成的 C++ 编译不过时，ekoc 报 rc=1 且 stderr 含「编译失败」
    if rc != 0 and ("编译失败" in err or "error:" in err.lower()):
        rc = "COMPILE-FAIL"
    return rc, out, err


def check(case, target, rc, out, err):
    """返回 (通过?, 失败原因列表)。

    期望 rc 是 COMPILE-FAIL 时**只校验 rc**，不校验输出内容 ——
    编译没过就没有 stdout / stderr 可断言，`panic: boom` 之类的片段
    在 g++ 的报错里当然找不到。那不是断言写错，是这条路径下没有输出。
    """
    bad = []
    want_rc = case.vm_rc if target == "vm" else case.nat_rc
    if want_rc == "COMPILE-FAIL":
        if rc != "COMPILE-FAIL":
            bad.append("期望 COMPILE-FAIL，实际 rc=%s（stderr: %s）"
                       % (rc, err[:90]))
        return (not bad), bad
    if want_rc is not None and rc != want_rc:
        bad.append("期望 rc=%s，实际 rc=%s" % (want_rc, rc))

    for frag in case.out_has:
        if frag not in out:
            bad.append("stdout 缺少 %r（实际 %r）" % (frag, out[:110]))
    for frag in case.out_not:
        if frag in out:
            bad.append("stdout 不该出现 %r（实际 %r）" % (frag, out[:110]))
    for frag in case.err_has:
        if frag not in err:
            bad.append("stderr 缺少 %r（实际 %r）" % (frag, err[:130]))
    for frag in case.err_not:
        if frag in err:
            bad.append("stderr 不该出现 %r（实际 %r）" % (frag, err[:130]))
    return (not bad), bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--target", choices=("vm", "native", "both"), default="vm")
    ap.add_argument("--only", help="只跑 tag 含该子串的用例")
    args = ap.parse_args()
    if not os.path.exists(EKOC):
        print("ERROR: ekoc.exe not found")
        return 2

    targets = ["vm", "native"] if args.target == "both" else [args.target]
    cases = [c for c in CASES if not args.only or args.only in c.tag]

    total = passed = 0
    failures = []
    for target in targets:
        print("=" * 72)
        print("target = %s" % target)
        print("=" * 72)
        for case in cases:
            rc, out, err = run_case(case, target)
            ok, bad = check(case, target, rc, out, err)
            total += 1
            if ok:
                passed += 1
                print("  PASS  %-24s %s" % (case.tag, case.note.split("。")[0]))
            else:
                print("  FAIL  %-24s %s" % (case.tag, case.note.split("。")[0]))
                for b in bad:
                    print("          - %s" % b)
                failures.append((target, case.tag, bad))
        print()

    try:
        os.rmdir(SCRATCH)
    except OSError:
        pass

    print("==== %d checks: %d passed / %d failed ====" % (total, passed, total - passed))
    return 0 if passed == total else 1


if __name__ == "__main__":
    sys.exit(main())