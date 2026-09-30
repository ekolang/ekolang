#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
除零语义（`/` 与 `%`）的行为校验器。

为什么不用 golden 文件
----------------------
除零的正确行为就是**中止程序**（编译期直接拒绝，或运行期 panic）。而
run_all_expected.py 的判定是「rc == 0 且 stdout 与 golden 逐字节相同」——
一个正确处理除零的程序永远不可能通过那套机制，硬塞进去只会诱使人把
「静默返回 0」这个 bug 存成规范（test_valrep.eko 第 10 节就是这么来的，
本轮已把它移出并改成负数截断）。

所以这里用**断言式校验**：每条用例写死「期望 rc」「期望 stderr 含什么」
「期望 stdout 含什么」。期望值来自 `docs/语言技术文档.md` 的语义定义
与语言常识，不是跑一遍抓下来存进去的。

覆盖三组
--------
1. 字面量零除数 → **编译期**报错，带行号列号。
2. 动态除数求值为 0 → **运行期**报错，不再是 0。
3. **非数值**除数（字符串 / nil / 布尔 / 数组）→ 仍然静默返回 0。
   这组是**回归护栏**：它们不是除零而是类型错误，本轮**没有**改它们。
   一旦哪天给它们也加了报错，这条会红，提醒同步更新本文件与文档。

同一批断言对 VM 与 native 各跑一遍（`--target both`），所以
「两个后端的除零信息一致」这件事是被自动盯住的，不靠人工比对。

用法::

    python test\\verify_divzero.py                # VM
    python test\\verify_divzero.py --target native
    python test\\verify_divzero.py --target both

退出码 0 = 全部符合断言；1 = 有断言失败。
"""
import argparse
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EKOC = os.path.join(ROOT, "interpreter", "ekoc.exe")
SCRATCH = os.path.join(ROOT, "test", "_vdz_scratch")

# 运行期除零的报错原文（两侧逐字节相同）：
#   错误 [0:0]: panic: 除数为 0
RUNTIME_FRAG = "panic: 除数为 0"
# 编译期除零的报错原文（两侧逐字节相同）：
#   错误 [行:列]: 除数是字面量 0：除零是错误，不能静默返回 0（…）
COMPILE_FRAG = "除数是字面量 0"


class Case:
    """一个校验用例。

    tag      用例名（同时是临时文件名）
    src      源文件内容
    vm_rc    VM 侧期望退出码；None = 不约束退出码
    nat_rc   native 侧期望退出码
    out_has  stdout 必须全部包含的片段
    out_not  stdout 必须全部**不**包含的片段
    err_has  stderr 必须全部包含的片段
    err_not  stderr 必须全部**不**包含的片段
    note     说清这条断言在钉什么
    """

    def __init__(self, tag, src, vm_rc=None, nat_rc=None,
                 out_has=(), out_not=(), err_has=(), err_not=(), note=""):
        self.tag = tag
        self.src = src
        self.vm_rc = vm_rc
        self.nat_rc = nat_rc
        self.out_has = list(out_has)
        self.out_not = list(out_not)
        self.err_has = list(err_has)
        self.err_not = list(err_not)
        self.note = note


CASES = [
    # ============ 1. 字面量零除数 → 编译期报错（带行列）============
    # 判据是「除数是**字面量** 0」：值在扫描 token / AST 时就已知，
    # 没有理由留到运行期。位置报在除数（那个 0）上，不是运算符上。
    Case("lit_int_div",
         'a := 1\nb := a / 0\n',
         vm_rc=1, nat_rc=1,
         err_has=[COMPILE_FRAG],
         out_not=["0"],
         note="最典型的除零。整份文件都编不过，所以除零用例不能放 golden"),
    Case("lit_int_mod",
         'a := 1\nb := a % 0\n',
         vm_rc=1, nat_rc=1,
         err_has=[COMPILE_FRAG],
         note="取模同样拦。以前的实现里 op_mod_int 和 op_div_int 各有一份"
              "「除零返回 0」，两条都要堵"),
    Case("lit_div_assign",
         'x := 8\nx /= 0\n',
         vm_rc=1, nat_rc=1,
         err_has=[COMPILE_FRAG],
         note="`/=` 复合赋值也是除零。VM 侧由 SemanticAnalyzer 扫 SLASH_ASSIGN "
              "token 拦下；native 侧由 parser 降级成的 BinaryExpr(\"/\") 命中同一处"),
    Case("lit_float_div",
         'a := 1.0\nb := a / 0\n',
         vm_rc=1, nat_rc=1,
         err_has=[COMPILE_FRAG],
         note="浮点零 0.0 也是除零。以前 `1.0 / 0` 返回 0.0，"
              "既不是 IEEE 的 +Inf 也没有任何提示"),
    Case("lit_neg_zero",
         'a := 1\nb := a / -0\n',
         vm_rc=1, nat_rc=1,
         err_has=[COMPILE_FRAG],
         note="`-0` 是取负运算套着字面量 0。两套前端都要下钻一层才能认出来"),
    Case("lit_paren_zero",
         'a := 1\nb := a / (0)\n',
         vm_rc=1, nat_rc=1,
         err_has=[COMPILE_FRAG],
         note="**括号**：native 的 AST 不保留括号（parser 命中 LPAREN 直接返回"
              "内层表达式），所以 `a / (0)` 在 native 上就是右操作数为 0 的"
              "BinaryExpr。VM 的 token 扫描若只认紧邻的字面量，这条就会"
              "「native 编译期报错 / VM 运行期 panic」—— 又一处两端不一致"),
    # ---- 位置一致性：同一段源码，两个后端报出**同一个**行:列 ----
    # 这条是整套改动里最难维持的性质：VM 侧从 token 拿位置，native 侧从
    # AST 节点拿位置，两条独立路径。上面 lit_* 各条只断言消息片段，
    # 这里把 `错误 [2:9]: ` 整段前缀钉死 —— 位置算错、算成两样，都会红。
    # （顺带记录：词法器给的**列号是 0-based**，与 ast.hpp:17 注释里
    #   写的「1-based，来自词法器」不符。既有偏差，两侧共用同一值，
    #   所以不影响一致性；这里如实按实测值断言。）
    Case("pos_exact_div",
         'a := 1\nb := a / 0\n',
         vm_rc=1, nat_rc=1,
         err_has=["错误 [2:9]: " + COMPILE_FRAG],
         note="位置报在**除数**（那个 0）上而不是运算符上：要改的是那个 0"),
    Case("pos_exact_paren",
         'a := 1\nb := a / (0)\n',
         vm_rc=1, nat_rc=1,
         err_has=["错误 [2:10]: " + COMPILE_FRAG],
         note="括号情形报的是括号**里**那个 0 的位置，仍是除数位置"),
    # ---- 误报护栏：这些必须照常编译运行 ----
    Case("lit_paren_expr_not_divzero",
         'print("a=", 1 / (0 + 1))\nprint("b=", 6 / (1 + 2))\n',
         vm_rc=0, nat_rc=0,
         out_has=["a= 1", "b= 2"],
         err_not=[COMPILE_FRAG],
         note="括号里**不止**一个零字面量时不得报错 —— 真正的除数是 1。"
              "判据要求「零字面量后面紧跟 ')'」正是为了区分这两种情况"),
    Case("lit_nonzero_ok",
         'print(10 / 4)\nprint(10 % 4)\nprint(7.5 / 2.5)\nprint(-7 / 2)\n',
         vm_rc=0, nat_rc=0,
         out_has=["2", "2", "3", "-3"],
         err_not=[COMPILE_FRAG],
         note="除数非零时一切照旧：向零截断、浮点不截断、负数向零"),

    # ============ 2. 动态除数求值为 0 → 运行期报错 ============
    # 除数编译期不可知，只能运行期判。两侧走 panic 通道，信息逐字节相同。
    Case("dyn_var_div",
         'd := 0\nprint("before")\nx := 10 / d\nprint("after")\n',
         vm_rc=1, nat_rc=1,
         out_has=["before"], out_not=["after"],
         err_has=[RUNTIME_FRAG],
         note="**这是 P0-2 的核心**。以前两侧都打印 `after 0`（静默 0，"
              "与「真的等于 0」不可区分）。现在运行期报错，"
              "且 panic 之前的输出保留、之后的不打印"),
    Case("dyn_var_mod",
         'd := 0\nx := 10 % d\n',
         vm_rc=1, nat_rc=1,
         err_has=[RUNTIME_FRAG],
         note="取模的动态除数"),
    Case("dyn_float_zero",
         'd := 0.0\nx := 10.0 / d\n',
         vm_rc=1, nat_rc=1,
         err_has=[RUNTIME_FRAG],
         note="运行期浮点零（含 -0.0：-0.0 == 0.0 为真）"),
    Case("dyn_div_assign",
         'x := 8\nd := 0\nx /= d\n',
         vm_rc=1, nat_rc=1,
         err_has=[RUNTIME_FRAG],
         note="`/=` 的运行期除数，三个复合赋值发射点里的**局部**形态"),
    # ↓ 下面两条补齐另外两个发射点。Compiler.hpp 里 emitDivZeroGuard 有 3 个
    #   复合赋值调用点：parseCompoundAssign（局部）/ 索引赋值 / 成员赋值。
    #   原先只有局部形态有用例，索引与成员两条路径的守卫从没被跑到过 ——
    #   漏一个就等于那条路径静默返回 0，而且不会有任何测试变红。
    Case("dyn_index_div_assign",
         'm := {"k": 8}\nd := 0\nm["k"] /= d\n',
         vm_rc=1, nat_rc=1,
         err_has=[RUNTIME_FRAG],
         note="**索引**复合赋值发射点。走 parseIndexAssignment 的 "
              "isCompoundAssign 分支，守卫在 OP_SET_ELEM 之前拦截"),
    Case("dyn_member_div_assign",
         'var o = {"x": 8}\nd := 0\no.x /= d\n',
         vm_rc=1, nat_rc=1,
         err_has=[RUNTIME_FRAG],
         note="**成员**复合赋值发射点。走 parseMemberAssign 的 "
              "isCompoundAssign 分支，守卫在 OP_SET_FIELD 之前拦截"),
    # ⚠️ 不要再为 `%=` 加用例：**eko 没有 `%=` 这个复合赋值运算符**。
    #   Compiler.hpp 的 isCompoundAssign 只认 `+= -= *= /=`，compoundToOp 里
    #   也没有 PERCENT_ASSIGN 分支，`m["k"] %= d` / `o.x %= d` / `x %= d` 三种
    #   形态在 VM 和 native 上**都是语法错误**（实测）：
    #       VM: 错误 [4:13]: 期望表达式（遇到 '='）
    #       native: [4:13] 语法错误: 期望表达式（遇到 '='）
    #
    #   所以三处守卫条件写 `compoundToOp(opKind) == OP_DIV_INT` 是**穷尽的**，
    #   不是漏了 MOD：除法类的复合赋值只有 `/=` 一个，而它三处都守卫了。
    #   往那个条件里加 `|| op == OP_MOD_INT` 只会写进永远不执行的死代码。
    #
    #   注意别和二元 `%` 搞混：`a % b` 是支持的、也有守卫（见上面的
    #   lit_int_mod / dyn_var_mod）。「有 `%` 没有 `%=`」是语言本身的不对称，
    #   要补 `%=` 是另一个议题（要动 Lexer 的 PERCENT_ASSIGN token），
    #   与除零守卫无关 —— 补的时候记得三处发射点都要跟着加。
    # 三条路径各自的非零对照：守卫不能误伤，`/=` 仍要算对。
    Case("dyn_index_div_assign_ok",
         'm := {"k": 8}\nd := 2\nm["k"] /= d\nprint(m["k"])\n',
         vm_rc=0, nat_rc=0,
         out_has=["4"],
         err_not=[RUNTIME_FRAG],
         note="非零除数下索引 `/=` 算术正确（8/2=4），守卫不误伤"),
    Case("dyn_member_div_assign_ok",
         'var o = {"x": 8}\nd := 2\no.x /= d\nprint(o.x)\n',
         vm_rc=0, nat_rc=0,
         out_has=["4"],
         err_not=[RUNTIME_FRAG],
         note="非零除数下成员 `/=` 算术正确（8/2=4），守卫不误伤"),
    Case("dyn_in_func",
         'func f(d) {\n    return 100 / d\n}\nprint("go")\nprint(f(0))\n',
         vm_rc=1, nat_rc=1,
         out_has=["go"], out_not=["100"],
         err_has=[RUNTIME_FRAG],
         note="除数来自函数参数时同样报错，不能因为「值是传进来的」就放过"),

    # ============ 3. 非数值除数 → 仍然静默返回 0（回归护栏）============
    # 这些不是除零，是**类型错误**：除数经 toInt/asInt 得到 0。
    # 本轮刻意**没有**改它们（改法需要一套类型错误机制，语言里没有），
    # 所以在这里钉死现状，防止以后有人以为「除零都拦了」而顺手改掉。
    Case("nonnum_str",
         'print(1 / "abc")\n',
         vm_rc=0, nat_rc=0,
         out_has=["0"],
         err_not=[RUNTIME_FRAG, COMPILE_FRAG],
         note="字符串除数。守卫只在「除数是**数值**零」时触发，"
              "非数值继续返回 0 —— 否则 native 会在这里抛错而 VM 返回 0，"
              "凭空造出一处两端不一致"),
    Case("nonnum_nil",
         'print(1 / nil)\n',
         vm_rc=0, nat_rc=0,
         out_has=["0"],
         err_not=[RUNTIME_FRAG, COMPILE_FRAG],
         note="nil 除数，同上"),
    Case("nonnum_bool",
         'print(1 / true)\n',
         vm_rc=0, nat_rc=0,
         out_has=["0"],
         err_not=[RUNTIME_FRAG, COMPILE_FRAG],
         note="布尔除数：toInt(true) == 0。**这是语言层面的债**："
              "文档没有类型错误机制，所以这里只能钉住现状"),
    Case("nonnum_array",
         'print(1 / [])\n',
         vm_rc=0, nat_rc=0,
         out_has=["0"],
         err_not=[RUNTIME_FRAG, COMPILE_FRAG],
         note="数组除数，同上"),
    Case("nonnum_str_mod",
         'print(1 % "abc")\n',
         vm_rc=0, nat_rc=0,
         out_has=["0"],
         err_not=[RUNTIME_FRAG, COMPILE_FRAG],
         note="取模的非数值除数"),
    Case("nonnum_nondivisor_dividend",
         'a := [1, 2]\nprint(0 / a)\n',
         vm_rc=0, nat_rc=0,
         out_has=["0"],
         err_not=[RUNTIME_FRAG, COMPILE_FRAG],
         note="非数值**被除数**而非除数：0 / 数组。守卫只看除数，"
              "所以这条不受影响（test_arith_coerce.eko 也钉了这条）"),
]


def run_case(case, target):
    os.makedirs(SCRATCH, exist_ok=True)
    path = os.path.join(SCRATCH, case.tag + ".eko")
    # newline="\n"：源码行尾固定成 LF，否则 Windows 上多出来的 \r 会让
    # 词法器算出的列号整体偏移一格。
    with open(path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(case.src)
    args = [EKOC, "--no-cache"]
    if target == "native":
        args.append("--target=native")
    args.append(path)
    try:
        p = subprocess.run(args, capture_output=True, timeout=600, cwd=ROOT)
        out = (p.stdout or b"").decode("utf-8", "replace")
        err = (p.stderr or b"").decode("utf-8", "replace")
        rc = p.returncode
    except subprocess.TimeoutExpired:
        out, err, rc = "", "", "TIMEOUT"
    finally:
        try:
            os.remove(path)
        except OSError:
            pass
    return rc, out, err


def check(case, target, rc, out, err):
    """返回 (通过?, 失败原因列表)。"""
    bad = []
    want_rc = case.vm_rc if target == "vm" else case.nat_rc
    if want_rc is not None and rc != want_rc:
        bad.append("期望 rc=%s，实际 rc=%s（stderr: %s）" % (want_rc, rc, err[:110]))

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

    npass = nfail = 0
    for target in targets:
        print("=" * 72)
        print("target: %s" % target)
        print("=" * 72)
        for c in cases:
            rc, out, err = run_case(c, target)
            ok, bad = check(c, target, rc, out, err)
            if ok:
                npass += 1
                print("  PASS  %-28s %s" % (c.tag, c.note))
            else:
                nfail += 1
                print("  FAIL  %-28s %s" % (c.tag, c.note))
                for b in bad:
                    print("        - %s" % b)
        print("")

    print("=" * 72)
    print("==== %d checks: %d passed / %d failed ====" % (npass + nfail, npass, nfail))
    print("=" * 72)
    return 1 if nfail else 0


if __name__ == "__main__":
    sys.exit(main())
