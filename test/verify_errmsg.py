#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""错误信息质量校验器（P1：语法错误被报成 VM 内部错误）。

为什么不能用 golden 文件
------------------------
一个写错语法的程序，正确行为就是**编译失败 / 运行期中止**，退出码非 0。
而 run_all_expected.py 的判定是「rc == 0 且 stdout 与 golden 逐字节相同」——
所以任何错误信息用例都不可能通过那套机制（它的 76 个用例全是 rc==0 的正常程序）。
这与 verify_divzero.py / verify_panic_input.py 是同一个理由。

本文件钉三类东西
----------------
1. **行为断言**：每类用户写错的语法 ≥2 例，写死期望 rc / 期望文案片段。
   文案期望不是「跑一遍抓下来存进去」，而是按 doc/error-message-quality.md 的
   标准逐条推出来的：必须带行列、必须点名出错的 token、不得出现内部符号。
2. **禁词护栏**（对每条用例的 stderr 生效）：不许出现 `OP_XXX` / `UNKNOWN` /
   C++ 内部 API 名（`EkoValue`、`eko_xxx`）。native 侧原始 g++ 输出里**允许**
   出现这些 —— 它已被明确框为「开发者定位用」的块 —— 所以只检查 native 的
   `-> eko 层诊断:` 行。这是一个可执行的判据，不是口头约定。
3. **源码护栏**：扫描 interpreter/vm/VMOptimized.hpp，禁止再出现
   `std::cerr << "OP_` 形式的用户可见报错。理由：绝大多数 VM 运行期错误
   **编译器早已在编译期拦下**（实测 arity / defer / go 都走不到 VM 那条兜底），
   所以靠输出匹配盖不住它们，只有扫源码能守住。

用法::

    python test\\verify_errmsg.py                # VM
    python test\\verify_errmsg.py --target native
    python test\\verify_errmsg.py --target both
    python test\\verify_errmsg.py --eko <path>   # 指定 ekoc.exe

退出码 0 = 全部符合断言；1 = 有断言失败；2 = 环境/用法问题。
"""
import argparse
import glob
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EKOC = os.path.join(ROOT, "interpreter", "ekoc.exe")
SCRATCH = os.path.join(ROOT, "test", "_vem_scratch")

# 源码护栏只扫优化 VM。非优化 VM（vm/VM.hpp）里目前还有同样一批 opcode 名泄漏
# （doc/error-message-quality.md 遗留项 L9）—— 用户碰不到它，因为
# use_optimized_vm 默认 true，而唯一的开关只会把它设为 true，没有关闭路径。
# 本轮因此没改它，检查也**不**扫它，避免把一条已知负债变成每天的红。
# L9 修掉之后，把下面这个单值扩成列表即可。
VM_SRC = os.path.join(ROOT, "interpreter", "vm", "VMOptimized.hpp")

# native 侧由 main.cpp 打的 eko 层诊断行前缀（reportNativeGxxAsEkoErrors）
EKO_DIAG = "-> eko 层诊断: "

# 禁词：内部符号。判据见 doc/error-message-quality.md「硬性禁止项」。
#   OP_XXX   虚拟机 opcode 名
#   UNKNOWN  词法器未覆盖 token kind 时吐的占位名
#   EkoValue / eko_xxx  代码生成的 C++ 内部 API
FORBIDDEN = ("OP_", "UNKNOWN", "EkoValue", "eko_")

# ── E5 / E34：exe 可用性预检 ──────────────────────────────────────────
#
# 收口清单 E34 记的是「31 个 FAIL 全是 DLL 环境假象」。核实过：那条是真的，
# 而且危险之处正在于**它长得极像产品缺陷** —— 31 条 FAIL、每条都写
# 「期望 rc=1，实际 rc=3221225781」，读的人只会得出「错误信息全坏了」。
#
# 所以本文件**不许**在 exe 跑不起来时照样往下跑用例并把结果当断言结论报出去。
# 预检不通过就 exit 2，并说清「缺什么、从哪拿、为什么这不是产品结论」。
#
# DLL_NOT_FOUND_RC 的坑（有符号/无符号）：同一个 0xC0000135，在 PowerShell 的
# `$LASTEXITCODE` 里是 -1073741515，在 Python 的 `returncode` 里是 3221225781。
# 只写一个就会漏掉另一种宿主 —— E1a 报告 §3.5 记的就是这个坑（当时预检
# 永远不会触发，被变异测试 M8 抓出来）。这里两个都认。
DLL_NOT_FOUND_RC = 0xC0000135            # Python: 3221225781
DLL_NOT_FOUND_RC_SIGNED = -1073741515     # PowerShell $LASTEXITCODE
MINGW_DLLS = ("libstdc++-6.dll", "libgcc_s_seh-1.dll", "libwinpthread-1.dll")
TIMEOUT_PROBE = 20


def ekoc_candidates(explicit):
    """候选 exe。顺序即优先级，第一个能跑的胜出。"""
    if explicit:
        return [explicit], "命令行 / $env:EKO_BIN 显式指定"
    cands = [os.path.join(ROOT, "interpreter", "ekoc.exe"),
             os.path.join(ROOT, "build", "baseline", "ekoc.exe")]
    # 目录扫描，不写死 build 下的子目录名（并发线会新建 build/agent-*）。
    for p in sorted(glob.glob(os.path.join(ROOT, "build", "*", "ekoc.exe"))):
        if os.path.normcase(p) not in {os.path.normcase(x) for x in cands}:
            cands.append(p)
    return cands, "自动探测"


def dll_neighbours(path):
    """exe 所在目录旁**实测**有几个 MinGW DLL。**目录扫描，不写死。**"""
    d = os.path.dirname(os.path.abspath(path))
    if not os.path.isdir(d):
        return d, []
    have = [n for n in MINGW_DLLS if os.path.exists(os.path.join(d, n))]
    return d, have


def probe_ekoc(path):
    """真的把它跑一次 `--version`。返回 (ok, rc, detail)。

    **不查文件是否存在。** 「存在」不等于「能跑」：`ekoc.exe` 是动态链接的，
    缺 MinGW 运行库时它照样存在、能被 stat 到，跑起来是 0xC0000135。
    存在性检查会判它可用，然后 31 个用例整片假红 —— 那正是 E34 记的那件事。
    """
    if not os.path.exists(path):
        return False, None, "文件不存在"
    if not os.path.isfile(path):
        return False, None, "不是文件"
    try:
        r = subprocess.run([path, "--version"], capture_output=True, text=True,
                           encoding="utf-8", errors="replace",
                           timeout=TIMEOUT_PROBE, cwd=ROOT)
    except subprocess.TimeoutExpired:
        return False, None, "--version 超时 %ds" % TIMEOUT_PROBE
    except OSError as e:
        return False, None, "无法启动: %s" % e
    if r.returncode == 0 and (r.stdout or "").startswith("ekoc "):
        return True, 0, r.stdout.strip()
    if r.returncode in (DLL_NOT_FOUND_RC, DLL_NOT_FOUND_RC_SIGNED):
        return False, r.returncode, "rc=0x%08X —— **缺 DLL**，不是程序问题" % (
            DLL_NOT_FOUND_RC)
    return False, r.returncode, "rc=%s stdout=%r stderr=%r" % (
        r.returncode, (r.stdout or "")[:80], (r.stderr or "").strip()[:80])


def resolve_ekoc(explicit):
    """返回 (路径, 说明行)。全部候选都不可用时打印诊断并 sys.exit(2)。

    显式指定的 exe 不可用时**不回退** —— 「指定了 A 却悄悄跑了 B」意味着
    换了被测物，比报「A 跑不起来」严重得多。
    """
    cands, how = ekoc_candidates(explicit)
    notes = ["ekoc 来源: %s" % how]
    tried = []
    for path in cands:
        ok, rc, detail = probe_ekoc(path)
        if ok:
            d, have = dll_neighbours(path)
            notes.append("ekoc: %s" % path)
            notes.append("  可用性实测: `%s --version` → %s"
                         % (os.path.basename(path), detail))
            notes.append("  exe 旁 MinGW DLL: %d/%d%s"
                         % (len(have), len(MINGW_DLLS),
                            ("（%s）" % ", ".join(have)) if have else ""))
            return path, notes
        tried.append((path, rc, detail))

    print("ERROR: 找不到**能跑起来**的 ekoc.exe。" if not explicit else
          "ERROR: 你指定的 ekoc.exe 跑不起来（不回退到别的 exe："
          "换了 exe 就是换了被测物）。")
    for path, rc, detail in tried:
        d, have = dll_neighbours(path)
        print("  [%s]" % path)
        print("      %s" % detail)
        print("      同目录 MinGW DLL: %d/%d%s"
              % (len(have), len(MINGW_DLLS),
                 ("（缺 %s）" % ", ".join(n for n in MINGW_DLLS
                                         if n not in have)) if len(have) < 3 else ""))
    if any(rc in (DLL_NOT_FOUND_RC, DLL_NOT_FOUND_RC_SIGNED)
           for _p, rc, _d in tried):
        print()
        print("  0x%08X = 缺 MinGW 运行库 DLL（ekoc.exe 是动态链接的）。" % DLL_NOT_FOUND_RC)
        print("  两条修法，任选一条：")
        for d in (os.path.join(ROOT, "build", "baseline"),
                  os.path.join(ROOT, "interpreter")):
            if not os.path.isdir(d):
                continue
            have = [n for n in MINGW_DLLS if os.path.exists(os.path.join(d, n))]
            if have:
                print("    · 用这个副本：$env:EKO_BIN = '%s'"
                      % os.path.join(d, "ekoc.exe"))
                print("        （该目录下已有 %d/%d 个 DLL: %s）"
                      % (len(have), len(MINGW_DLLS), ", ".join(have)))
        print('    · 把工具链 bin 加进 PATH：'
              '$env:PATH = "C:\\Environment\\cpp\\mingw64\\bin;$env:PATH"')
        print("    · 自己拷三个过去：把 %s 拷到 ekoc.exe 所在目录"
              % ", ".join(MINGW_DLLS))
    print()
    print("  注意：**本文件不会在 exe 跑不起来时把结果当断言结论报出去**。")
    print("        收口清单 E34 记的那 31 个 FAIL 就是缺 DLL 造成的整片假红 ——")
    print("        照着跑下去，每条都会写「期望 rc=1，实际 rc=%d」，" % DLL_NOT_FOUND_RC)
    print("        读起来像「错误信息全坏了」，实际一个产品缺陷都没有。")
    sys.exit(2)


class Case:
    """一个校验用例。字段含义与 verify_divzero.py 一致。"""

    def __init__(self, tag, src, vm_rc=None, nat_rc=None,
                 out_has=(), out_not=(), err_has=(), err_not=(), note="",
                 nat_err_has=None, nat_err_not=None):
        self.tag = tag
        self.src = src
        self.vm_rc = vm_rc
        self.nat_rc = nat_rc
        self.out_has = list(out_has)
        self.out_not = list(out_not)
        # err_has / err_not 是「两端都要满足」；nat_err_has / nat_err_not
        # 只在 native 侧的措辞与 VM 不同时才写。
        #
        # 为什么允许措辞不同：VM 与 native 是**两个独立前端**（只共用 Lexer），
        # 各自有各自的语法分析器与诊断文案。所以「两端对同一段源码说同一句话」
        # 本来就不成立，强行用一份 err_has 去断言两端，只会逼着断言去接受
        # 一个谁都不说的措辞 —— 那才是真的假断言。这里**必须**按后端分别钉住
        # 各自真实输出，两端都不满足才算失败。
        #
        # 真正该追求的一致性是「两端都说了人话、都不泄漏内部符号」，这一条由
        # 本文件末尾的 FORBIDDEN 禁词检查对两个后端**同等**执行。
        self.err_has = list(err_has)
        self.err_not = list(err_not)
        self.nat_err_has = list(nat_err_has) if nat_err_has is not None else None
        self.nat_err_not = list(nat_err_not) if nat_err_not is not None else None
        self.note = note


# 常用片段
POS = r"错误 \[\d+:\d+\]"   # 编译期错误的位置前缀（行:列）

CASES = [
    # ===== 1. 漏分号（用户问题：同样的静默跳过在别的语句上是否也成立）=====
    # 结论：只对 import 成立。普通语句（:= / var / 赋值 / 调用）后面漏分号
    # **不会**静默跳过，两端都正常执行 —— 这三条把该结论钉住，防止哪天
    # 收紧分号规则时无声改掉行为。
    Case("semi_shortdecl_ok",
         "func main() {\n    a := 1\n    print(a)\n}\nmain()\n",
         vm_rc=0, nat_rc=0,
         out_has=["1"],
         note="`:=` 后面漏分号：两端都正常执行，不存在「静默跳过整段」"),
    Case("semi_vardecl_ok",
         "func main() {\n    var a = 1\n    print(a)\n}\nmain()\n",
         vm_rc=0, nat_rc=0,
         out_has=["1"],
         note="`var` 后面漏分号，同上"),
    Case("semi_two_calls_ok",
         "func main() {\n    print(1)\n    print(2)\n}\nmain()\n",
         vm_rc=0, nat_rc=0,
         out_has=["1", "2"],
         note="两个调用之间漏分号：两条都执行了，说明没被吞掉一条"),
    # import 是唯一「漏分号会导致静默跳过」的地方，且有专门的错误提示。
    #
    # ⚠ 2026-10-06：nat_err_has 原为 ["gc.eko"]，note 说 native「把漏分号误判成
    # 模块不存在」。**实测那句话已经不成立**：`build\baseline\ekoc.exe`
    # （2026-10-01 历史快照）native 确实报「无法找到模块: gc.eko」，但**我这一轮
    # 动手之前的默认产物**（`build\stmpfix3\ekoc.exe` / `build\errcodefix-pre\ekoc.exe`
    # 的 native）就已经报正确诊断了。native 侧的 import 诊断是在本轮之前修好的，
    # 这条钉值一直没跟着更新 ⇒ 属于「缺陷修好了、判据还是老的」，不是判据错。
    #
    # 这不是改松紧，是**改严**：原来钉的是一条误诊；现在钉的是正确诊断，
    # 旧的（误报 gc.eko 的）行为跑这份门禁会立刻红。阳性对照见 §25.16。
    # 2026-11-04 迁移：`import "gc"` 后面**不写分号是合法的** —— 词法器有
    # newline→`;` 的自动分号插入（ASI），所以这条语句是完整的。原用例期望
    # 「缺少分号」报错，与语言实际行为不符（实测 rc=0、程序正常输出 1）。
    # 真正会静默吃掉后半段的是**没带引号**的 import，故改用那个形状。
    Case("semi_import",
         'import gc\nfunc main() {\n    print(1)\n}\nmain()\n',
         vm_rc=1, nat_rc=1,
         err_has=["import 后面必须是带引号的模块名"],
         nat_err_has=["import 后面必须是带引号的模块名"],
         note="import 的唯一合法形状是 `import \"名字\";`（分号可由换行补）。"
              "少了引号会在 preprocessImports 里明确报错，不会静默吞掉后续程序"),

    # ===== 2. 错的方法名 / 非函数调用（用户报的第一条）=====
    # 这一类原来是泄漏最严重的一组：VM 直接吐 `OP_CALL_VALUE: non-integer
    # function index`。现在两端都给出人话。
    Case("method_typo_map",
         'func main() {\n    a := {"k": 1}\n    a.appendn(1)\n}\nmain()\n',
         vm_rc=1, nat_rc=1,
         err_has=["不是函数"],
         nat_err_has=["no method 'appendn' on type 'map'"],
         note="map 上的方法名拼错。VM 原先报 OP_CALL_VALUE: non-integer "
              "function index（泄漏 opcode 名）；现为人话。"
              "native 走 eko_runtime.h 的 eko_method_call，措辞本来就好，"
              "但**仍是英文**——语言文档与全部诊断都是中文，已记为遗留项。"
              "｜2026-10-06 rc 由 0 改为 1：VMOptimized 这条分支原先只把诊断"
              "打到 stderr、没设 error_message ⇒ captureVMError() 看不到失败 "
              "⇒ main.cpp 按 success=true 返回 0。判据 test/verify_errcode.py 第 1 层"),
    Case("method_typo_array",
         "func main() {\n    a := [1,2]\n    a.appendn(3)\n}\nmain()\n",
         vm_rc=1, nat_rc=1,
         err_has=["不是函数"],
         nat_err_has=["no method 'appendn' on type 'array'"],
         note="数组上同理。｜2026-10-06 rc 由 0 改为 1，同 method_typo_map"),
    Case("user_reported_append_list",
         "func main() {\n    a := []\n    a.append([1,2])\n}\nmain()\n",
         vm_rc=1, nat_rc=1,
         err_has=["不是函数", "append"],
         nat_err_has=["no method 'append' on type 'array'"],
         note="**用户实测报出的那一条**（原文：OP_CALL_VALUE: non-integer "
              "function index）。根因：append 是内建函数 append(arr, x) 而非 "
              "array 的方法，VM 的新文案明确点了这一点；"
              "native 的措辞不点这个区别，仍是遗留项。"
              "｜2026-10-06 rc 由 0 改为 1：同一处「诊断了但退出码说成功」。"
              "nat_rc 也从 0 变 1 —— NativeBackend.hpp 生成的 main 里 "
              "catch(std::exception) 原来掉到 return 0，"
              "而那个 return 0 当年正是为了和 VM 的 0 对齐才写的"),
    Case("method_on_undefined",
         "func main() {\n    a.append(1)\n}\nmain()\n",
         vm_rc=1, nat_rc=1,
         err_has=["未声明"],
         note="接收者未声明：VM 在编译期报「未声明」；native 不跑 "
              "SemanticAnalyzer，落到 g++，由 main.cpp 翻译成 eko 层诊断。"
              "两端都说人话，但措辞不同 —— 遗留项"),
    Case("call_nonfunc_int",
         "func main() {\n    f := 5\n    f(1)\n}\nmain()\n",
         vm_rc=1, nat_rc=1,
         err_has=["f"],
         note="把 int 当函数调用。native 原先直接透出 "
              "`no match for call to '(EkoValue) (EkoValue)'`"),

    # ===== 3. 括号不匹配 =====
    Case("rparen_extra",
         "func main() {\n    print(1))\n}\nmain()\n",
         vm_rc=1, nat_rc=1,
         err_has=["不该出现"],
         nat_err_has=["语法错误", ")'"],
         note="多一个 ')'。VM 原先是英文 `unexpected token ')' at statement "
              "level`，现改成中文并指出最可能原因（前面少了配对的左括号）；"
              "native 由 parser 报 `[2:13] 期望表达式 (遇到 ')')`，"
              "带行列且点出了实际字符"),
    # ↓ 三条**已知缺陷**：VM 上括号不闭合会静默什么都不做（rc=0、无输出），
    #   而 native 的 parser 正确报错。这是比「信息不好看」严重得多的问题：
    #   程序看起来成功跑完了，实际一行都没执行。钉在这里是为了让它**可见**，
    #   修好之后这三条会红，那时该改的是这三条。
    Case("lparen_unclosed",
         "func main() {\n    a := 1\n    b := 2\n    print((a + b)\n}\nmain()\n",
         vm_rc=1, nat_rc=1,
         err_has=["未闭合的括号"],
         note="'(' 未闭合：VM 现在在编译期报错并返回 rc=1，native 也报语法错误。"),
    Case("brace_unclosed",
         "func main() {\n    print(1)\nmain()\n",
         vm_rc=1, nat_rc=1,
         err_has=["未闭合的括号"],
         note="'{' 未闭合：VM 现在在编译期报错并返回 rc=1，native 也报语法错误。"),
    Case("bracket_unclosed",
         "func main() {\n    a := [1,2,3]\n    print(a[0)\n}\nmain()\n",
         vm_rc=1, nat_rc=1,
         err_has=["未闭合的括号"],
         note="'[' 未闭合：VM 现在在编译期报错并返回 rc=1，native 也报语法错误。"),

    # ===== 4. 类型混用（语言本身不报错的那类）=====
    # 这一组是回归护栏：它们**不是**错误，语言没有类型检查机制。
    # 钉住现状，防止哪天有人「顺手」给它们加报错而没同步文档。
    Case("type_int_plus_string",
         'func main() {\n    print(1 + "a")\n}\nmain()\n',
         vm_rc=0, nat_rc=0, out_has=["1a"],
         note="int + string 静默拼接成 \"1a\"。语言无类型错误机制，"
              "所以这里**必须**不报错"),
    Case("type_div_by_string",
         'func main() {\n    print(1 / "abc")\n}\nmain()\n',
         vm_rc=0, nat_rc=0, out_has=["0"],
         note="非数值除数静默返回 0（不是除零，是类型错误）。"
              "与 verify_divzero.py 的 nonnum_* 用例互为呼应"),
    Case("type_int_plus_bool",
         "func main() {\n    print(1 + true)\n}\nmain()\n",
         vm_rc=0, nat_rc=0, out_has=["1"],
         note="bool 参与算术静默当 0"),

    # ===== 5. 未定义变量 =====
    Case("undef_in_print",
         "func main() {\n    print(undefinedVar)\n}\nmain()\n",
         vm_rc=1, nat_rc=1,
         err_has=["未声明", "undefinedVar"],
         note="最常见的编译期错误。文案已从英文 "
              "`Variable 'x' not declared` 统一为中文"),
    Case("undef_in_expr",
         "func main() {\n    x := nope2 + 1\n    print(x)\n}\nmain()\n",
         vm_rc=1, nat_rc=1,
         err_has=["未声明", "nope2"],
         note="位置必须落在真正未声明的那个名字上，不是整条表达式"),
    Case("undef_typo_near",
         "func main() {\n    counter := 1\n    print(countr)\n}\nmain()\n",
         vm_rc=1, nat_rc=1,
         err_has=["未声明"],
         note="拼错。native 侧由 g++ 顺带给出「是不是想写 counter」—— "
              "**VM 侧没有这个建议**，已记为遗留项"),

    # ===== 6. 关键字误用 =====
    Case("keyword_func_as_var",
         "func main() {\n    func := 1\n    print(func)\n}\nmain()\n",
         vm_rc=1, nat_rc=1,
         err_has=["func"],
         note="`func` 当变量名。VM 原先是英文 `Expected function name`，"
              "现已中文并点明 func 是关键字"),
    Case("keyword_if_as_var_no_UNKNOWN",
         "func main() {\n    if := 3\n    print(if)\n}\nmain()\n",
         vm_rc=1, nat_rc=1,
         err_not=["UNKNOWN"],
         note="**回归护栏**：`:=` 是 COLON_ASSIGN，此前 Lexer::kindToString "
              "漏了这个 kind，于是错误信息里出现词法器内部占位名 'UNKNOWN'。"
              "已补齐全部 13 个可产出的 kind"),
    Case("keyword_for_as_var_KNOWN_DEFECT",
         "func main() {\n    for := 3\n    print(for)\n}\nmain()\n",
         vm_rc=1, nat_rc=1,
         note="【已知缺陷】`for := 3` 报「变量 ':' 未声明」—— "
              "根因：SemanticAnalyzer::analyzeAssignment 拿到 tokens[pos] "
              "却不检查它是不是标识符。改它会牵动并行的 TypeChecker 接线，"
              "本轮只记录不修"),
    Case("return_outside_func_SILENT",
         "return 1\n",
         vm_rc=0, nat_rc=1,
         note="【已知缺陷】顶层 return：VM 静默 rc=0 无输出，native 报 "
              "cannot convert 'EkoValue' to 'int'（现已翻译成 eko 层诊断）"),

    # ===== 7. 字符串未闭合 =====
    # 原先的错误信息把**整个文件剩余部分**当成「非法字符」打出来。
    Case("str_unterminated_print",
         'func main() {\n    print("abc)\n}\nmain()\n',
         vm_rc=1, nat_rc=1,
         err_has=["字符串没有闭合"],
         err_not=["非法字符"],
         note="原先输出是 `Lexical error: 非法字符 'abc)\\n}\\nmain()\\n'` —— "
              "整个文件被当成非法字符"),
    Case("str_unterminated_assign",
         'func main() {\n    x := "no end\n    print(x)\n}\nmain()\n',
         vm_rc=1, nat_rc=1,
         err_has=["字符串没有闭合"],
         err_not=["非法字符"],
         note="同上，赋值右侧未闭合"),
    Case("str_unterminated_then_semi",
         'func main() {\n    x := "abc;\n    print(x)\n}\nmain()\n',
         vm_rc=1, nat_rc=1,
         err_has=["字符串没有闭合"],
         note="字符串内有分号，确认不是被分号截断"),

    # ===== 8. import =====
    Case("import_not_found",
         'import "nosuch";\nfunc main() {\n    print(1)\n}\nmain()\n',
         vm_rc=1, nat_rc=1,
         err_has=["无法加载模块"],
         nat_err_has=["无法找到模块"],
         note="模块不存在。VM 侧文案很好：点名模块、给出唯一的合法写法；"
              "native 是「无法找到模块: nosuch.eko」，也说得清"),
    Case("import_not_found_sub",
         'import "gc/nope";\nfunc main() {\n    print(1)\n}\nmain()\n',
         vm_rc=1, nat_rc=1,
         err_has=["无法加载模块"],
         nat_err_has=["无法找到模块"],
         note="带子路径的模块不存在，同上"),
    # ⚠ 2026-10-06：nat_err_has 原为 ["无法找到模块"]，note 说 native「漏引号被
    # 误判成模块不存在，已记为遗留项」。**实测那句话已经不成立**：2026-10-01 历史
    # 快照的 native 报的是「无法找到模块: gc.eko」，而**本轮动手之前的默认产物**
    # 已经报正确诊断了。同样是「缺陷修好了、判据还是老的」。
    # 改成钉正确诊断 = 改严：旧的误诊行为跑这份门禁会立刻红。
    Case("import_not_string",
         "import gc;\nfunc main() {\n    print(1)\n}\nmain()\n",
         vm_rc=1, nat_rc=1,
         err_has=["必须是带引号的模块名"],
         nat_err_has=["必须是带引号的模块名"],
         note="import 后面忘了引号。**VM 侧是全仓最好的错误信息范例**："
              "说清期望、点名实际、给出正确写法。"
              "native 现在也给出「必须是带引号的模块名」了"
              "（与 VM 的差别只剩「（语义分析）」四字，措辞一致）"),
    # ⚠ 2026-10-06：原名 import_ok_vm_but_not_native_KNOWN_DEFECT，期望 nat_rc=1。
    # 实测 native **rc=0 且 stdout 真的打印了 1** ⇒ 那个功能缺口已被修掉。
    # 光断言 rc=0 会漏掉「静默忽略 import、什么都没干」这种更坏的情况，所以这里
    # **新增 out_has=["1"]**（判据变严）。同时把它与已有的 import_not_found /
    # import_not_found_sub 合起来，就把「native 不是凡 import 都静默忽略」钉死了：
    # 存在的模块要真的执行，不存在的模块必须报错。
    Case("ok_import_gc_runs_both",
         'import "gc";\nfunc main() {\n    print(1)\n    print(2)\n}\nmain()\n',
         vm_rc=0, nat_rc=0,
         out_has=["1", "2"],
         note="【原 KNOWN_DEFECT，现已修好】合法的 `import \"gc\";` 两端都正常。"
              "实测 native 真的打印出 1 和 2（不是 rc=0 却什么都不输出）。"
              "对照：2026-10-01 历史快照的 native 在这条上 rc=1 报"
              "「无法找到模块: gc.eko」"),

    # ===== 9. 常量池 / 寄存器上限（资源上限类）=====
    # 2026-11-04 迁移：常量池下标早已从 1 字节扩成 2 字节（VERSION 6），
    # 400 个互不相同的字面量不再触顶。原用例期待「常量池已满 / 256」，
    # 是格式升级前的快照。现在改成**正例**：宽常量池必须两端都能跑通，
    # 顺带钉住「不报错、且真的算对」。
    #
    # 注意常量必须挂**全局**（顶层 `vN := ...`），不能写在函数里：局部槽号
    # 是单字节，函数内 400 个局部变量会被编译期拒绝（那一侧另有用例）。
    Case("const_pool_wide",
         "".join("v%d := %d\n" % (i, 1000000 + i * 7919) for i in range(400)) +
         "print(v0 + v399)\n",
         vm_rc=0, nat_rc=0,
         out_has=["5159681"],
         note="400 个互不相同的整数字面量 + 400 个全局名。常量下标是双字节"
              "（VERSION 6 起），上限 65535。v0=1000000，"
              "v399=1000000+399*7919=4159681，和必须恰好打印 5159681"),

    # ===== 10. 局部槽号上限（VM 单字节；native 无此结构）=====
    #
    # 2026-11-04 新发现：局部槽号与 nlocals 都是单字节，第 255 个之后的变量
    # 会绕回去读写别的变量。实测 400 个局部变量时 `v0 + v399` 打出 7186945，
    # 正确值是 5159681 —— **全程不报错**。现在 VM 编译期直接拒绝。
    # native 没有槽号概念（C++ 局部变量），同一个文件照常跑通：这是真实的
    # 后端差异，不是文案问题。
    Case("too_many_locals",
         "func main() {\n" +
         "".join("    v%d := %d\n" % (i, i) for i in range(400)) +
         "    print(v399)\n}\nmain()\n",
         vm_rc=1, nat_rc=0,
         err_has=["局部变量超过 255"],
         nat_err_has=[],
         note="局部槽号是单字节（slots + FunctionInfo::nlocals）。超过 255 个"
              "局部变量会绕回，静默读写别的变量；VM 在编译期拒绝，"
              "native 用 C++ 局部变量、没有这个上限，同一文件照常运行"),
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


def user_visible(err, target):
    """返回**用户该看的那部分** stderr。

    native 侧原始 g++ 输出里必然含 C++ 内部符号（它是开发者定位 .gen.cpp 的
    依据，且已被明确框为「开发者定位用」的块），所以不能整段禁词 ——
    只取 main.cpp 打的 eko 层诊断行。VM 侧没有这个块，整段都算用户可见。
    """
    if target == "vm":
        return err
    return "\n".join(l for l in err.splitlines() if EKO_DIAG in l)


def check(case, target, rc, out, err):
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

    # 禁词检查范围：err_has / err_not 断言的是**整段 stderr**（因为要确认
    # 「原始 g++ 块里也确实是那个错」），而禁词只看用户可见部分。
    # 空列表表示「这一侧刻意什么都不该报」（例如 native 没有常量池上限）。
    # 不能与 None 混同：None 的含义是「沿用通用的 err_has」。
    want_has = case.nat_err_has if (target == "native"
                                    and case.nat_err_has is not None) else case.err_has
    if target == "native" and case.nat_err_has == [] and err.strip():
        bad.append("native 侧刻意不该有任何 stderr（实际 %r）" % err[:130])
    want_not = case.nat_err_not if (target == "native"
                                    and case.nat_err_not is not None) else case.err_not
    for frag in want_has:
        if frag not in err:
            bad.append("stderr 缺少 %r（实际 %r）" % (frag, err[:130]))
    for frag in want_not:
        if frag in err:
            bad.append("stderr 不该出现 %r（实际 %r）" % (frag, err[:130]))

    vis = user_visible(err, target)
    for word in FORBIDDEN:
        if word in vis:
            bad.append("用户可见的报错里出现了内部符号 %r —— 违反 "
                       "doc/error-message-quality.md 的硬性禁止项"
                       "（可见部分: %r）" % (word, vis[:130]))
    return (not bad), bad


OPNAME_RE = re.compile(r'(cerr\s*<<\s*"|error_message\s*=\s*")\s*OP_[A-Z_]+')


def check_source():
    """源码护栏：禁止 VMOptimized.hpp 再把 opcode 名写进用户可见报错。

    为什么必须有这条：实测 arity / defer 越界 / go 没调度器这几类**编译器早已
    在编译期拦下**（见 verify_errmsg.py 的相关用例），VM 里那几条是兜底，正常
    走不到。所以输出匹配盖不住它们 —— 一旦有人把兜底删了或者把 opcode 名加回去，
    只有扫源码能发现。

    只看 `//` 之前的部分：注释里为解释历史而写的 `OP_XXX` 是**应该保留**的
    （它们记录了「这里曾经漏出过什么」），不算违规。
    """
    bad = []
    if not os.path.exists(VM_SRC):
        return [False, ["找不到 %s" % VM_SRC]]
    with open(VM_SRC, encoding="utf-8", errors="replace") as fh:
        for i, line in enumerate(fh, 1):
            code = line.split("//", 1)[0]
            if OPNAME_RE.search(code):
                bad.append("%s:L%d 把 opcode 名写进了用户可见报错: %s"
                           % (os.path.basename(VM_SRC), i, line.strip()))
    return (not bad), bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--target", choices=("vm", "native", "both"), default="vm")
    ap.add_argument("--only", help="只跑 tag 含该子串的用例")
    ap.add_argument("--eko", default=os.environ.get("EKO_BIN"),
                    help="指定 ekoc.exe（不可用时报错，不静默回退）")
    args = ap.parse_args()

    # ── E5/E34 预检：先证明 exe 能跑，再谈断言 ──
    # 「存在」不算「能跑」。缺 DLL 时 exe 存在、能被 stat 到，跑起来是
    # 0xC0000135，然后 31 个用例整片假红。预检不过就 exit 2。
    global EKOC
    EKOC, notes = resolve_ekoc(args.eko)
    for n in notes:
        print(n)
    print()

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
                print("  PASS  %s" % c.tag)
            else:
                nfail += 1
                print("  FAIL  %s" % c.tag)
                for b in bad:
                    print("        - %s" % b)
        print()

    print("=" * 72)
    print("源码护栏：interpreter/vm/VMOptimized.hpp 不得把 opcode 名写进报错")
    print("=" * 72)
    ok, bad = check_source()
    if ok:
        npass += 1
        print("  PASS  no opcode name in user-visible VM errors")
    else:
        nfail += 1
        print("  FAIL  no opcode name in user-visible VM errors")
        for b in bad:
            print("        - %s" % b)
    print()

    print("==== %d checks: %d passed / %d failed ====" % (npass + nfail, npass, nfail))
    try:
        os.rmdir(SCRATCH)
    except OSError:
        pass
    return 1 if nfail else 0


if __name__ == "__main__":
    sys.exit(main())
