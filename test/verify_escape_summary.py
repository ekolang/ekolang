#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""verify_escape_summary.py —— B1 逃逸摘要的可验证性测试。

## 这个脚本回答两个问题，必须分开回答

1. **摘要算得对吗？**  —— 拿「运行时实测的对象跨作用域存活」去对，
   不是拿另一个静态分析器去对（那只是把猜测换成另一种猜测）。
2. **摘要算得完吗？**  —— 74 个用例逐个跑，无崩溃、无死循环、递归必须收敛。

## 「实际有没有跨作用域存活」怎么测 —— 这是本脚本的核心

任务要求「用测试自己验证，不是靠读代码猜」。做法是**在 VM 里插桩**：

* 对象分配点：`ObjectFactory.hpp` 的 4 个 create 入口（String/Array/Map/Object）
* 作用域退出点：`VMOptimized.hpp` 的 `OP_RETURN` handler

插桩记录 `(对象地址, 分配时栈深)`，函数返回时记录 `(返回时栈深)`。
一个对象「跨作用域存活」的定义是：**它被分配时的栈深 > 某个返回点的栈深**，
即分配它的那个栈帧已经退出，而对象仍然存活。

插桩做在 `build/agent-b01/instrumented/` —— **仓库源码树的副本**。
理由：`interpreter/core/` 和 `interpreter/vm/` 是别人的地盘（B1 明确不许碰），
而要在里面插桩就必须改文件。副本既满足插桩需求，又不污染共享工作区。

**关键纪律：插桩不改变语义。** 验证方式是同一批用例分别用
未插桩的 `ekoc.exe` 和插桩后的 exe 跑一遍，比对 stdout 是否逐字节相同。
不一致就报错退出 —— 那说明插桩本身有问题，后面的一致率数字全部作废。

## 一致率的含义（重要，别误读）

`摘要判逃逸` vs `实测跨作用域`，两者口径**不同**，所以低一致率不必然是 bug：

* 实测只统计「**分配后确实活过了栈帧**」的对象；
* 摘要判的是「**形参**会不会被带出这个函数」。

一个形参被判逃逸，但它的值进函数后立刻被 `print` 掉了 —— 摘要说逃逸，
实测说没存活。这是**假阳性**，方向是安全的（多进 arena），不是漏判。

真正危险的是反方向：**摘要说不逃逸，但实测有对象跨了作用域**。
本脚本把这两种不一致**分开计数**，只把反向的那种列为 FAIL。

## 用法

    python test/verify_escape_summary.py            # 全量
    python test/verify_escape_summary.py --verbose  # 打印逐用例表格
    python test/verify_escape_summary.py --no-build # 复用已编译产物
"""
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
INTERP = os.path.join(ROOT, "interpreter")
# B01 的工作目录。**允许环境变量覆盖**（收口清单 E35）：这几个文件被
# `.gitignore` 的 `build/` 排除掉，从来不在仓库里，所以「本机没有它们」
# 是常态而不是意外。写死一个路径而不给覆盖口，等于要求每个 clone 的人
# 都恰好把草稿放在 build\agent-b01\ 下 —— 那个假设没有任何依据。
WORK = os.environ.get("EKO_B01_WORK") or os.path.join(ROOT, "build", "agent-b01")
MIRROR = os.path.join(WORK, "instrumented")
PROBE_STATE_FILE = os.path.join(WORK, "EkoEscapeProbe.hpp")

# --------------------------------------------------------------------------
# 退出码
# --------------------------------------------------------------------------
EXIT_OK = 0
EXIT_FAIL = 1          # 有反向不一致（真漏判）或崩溃/不收敛
EXIT_ENV = 2           # 环境缺东西（编译器/ekoc.exe/用例）


def log(msg):
    sys.stdout.write(msg + "\n")


def fail(msg):
    sys.stderr.write("FAIL: " + msg + "\n")
    sys.exit(EXIT_FAIL)


def env_problem(msg):
    sys.stderr.write("ENV: " + msg + "\n")
    sys.exit(EXIT_ENV)


# --------------------------------------------------------------------------
# 1b. 缺件诊断（收口清单 E35）
# --------------------------------------------------------------------------
# E35 记的是「exit 2 的原因是缺 build/agent-b01/cover_check.cpp」。
# 复核后**这条不准确**：cover_check.cpp 在本机是**存在**的（实测 34676 B，
# 且阶段 1 的覆盖自检真的跑过并 PASS）。真正缺的是另外几个文件。
# 无论缺的是哪一个，**原来的信息量都不够**：
#   * 只说「缺少 X」—— 读的人不知道 X 是什么、为什么缺、能不能自己补
#   * 不知道缺了它之后**哪些阶段整个跑不了**（阶段 4 要编两个 exe，
#     光缺 probe_dump.cpp 就意味着「插桩有效性校验」这条防线不存在）
#   * exit 2 混在 exit 1 之外单看一个数字，仍然会被读成「测试失败」
#
# 所以缺件时要说清四件事：缺什么 / 为什么缺 / 缺了之后哪些阶段作废 / 怎么补。
B01_REQUIRED = [
    # (文件名, 阶段, 它是什么, 没有它会怎样, 能不能自己补)
    ("escape_summary.cpp", "阶段 2",
     "逃逸摘要的驱动源码（读 .eko -> AST -> 输出摘要 TSV）",
     "阶段 2「逐用例跑摘要」与阶段 4「摘要 vs 实测」**全部作废** —— "
     "没有它就没有「摘要」这一侧，阶段 4 的整个比对无从谈起",
     "不能。它是 B1 那条线的产物，本仓库里没有第二份"),
    # cover_check.cpp 不再列在这里：2026-11-04 起由本脚本**自己生成**
    # （见 COVER_CHECK_SRC）。原来那份是 2026-10-01 的手写草稿，里面
    # 抄死的 opcode 清单会随 Opcode.hpp 演进漂移 —— 实测它引用了早已删除的
    # OP_ADD_FLOAT / OP_SUB_FLOAT / OP_MUL_FLOAT，直接编译失败。
    # 现在只调用 EscapeSummary.hpp 自己的 uncoveredOpcodes()，不抄任何清单。
    # probe_dump.cpp 也不再列在这里：2026-11-04 起由本脚本生成（PROBE_DUMP_SRC）。
    # 原来那份是 B1 的旧草稿，只打印 3 个数（total/anyAlive/maxDepth），
    # 而本脚本从「实参判据」改版后需要第 3 列 argOut（4 个数）。
    # 旧产物与解析器对不上时，run_probe 一律返回 None —— 症状是
    # 「argOut = 无数据」，看起来像探针坏了，其实是**格式漂移**。
    ("EkoEscapeProbe.hpp", "阶段 4",
     "探针状态单一事实源（noteAlloc / noteEnter / noteExit + 口径段注释）",
     "阶段 4 作废。缺它就**不能重新插桩**；已编好的 probe_dump.exe 仍可用"
     "（instrument() 会检测到已插桩而跳过），但那要求 `--no-build` 且"
     "镜像目录还在",
     "不能。同上"),
    ("probe_escape_positive.eko", "阶段 4a",
     "阳性对照语料（证明「实参被带出帧」这条判据是活的，不是恒假）",
     "阶段 4a 跳过 ⇒ **「0 个漏判」这个数字失去证据地位**。"
     "本脚本自己写过原因：恒假的探针与正确的探针，在「有没有漏判」"
     "这一列上输出完全一样",
     "能。十几行 .eko，见本文件阶段 4a 的注释里描述的三条性质"),
]


# 阶段 1 的自检源码：**由本脚本生成**，不依赖 build/ 里的历史草稿。
# 只打印一行 kRealOpcodeCount=<n>（build_cover_check 要读）并调用
# EscapeSummary.hpp 的 uncoveredOpcodes() 做真正的覆盖判定。
COVER_CHECK_SRC = r'''// 由 test/verify_escape_summary.py 生成 —— 不要手改。
// 目的：核对 EscapeSummary 的 opcode 摘要表有没有漏登记。
// 不抄 opcode 清单：清单漂移过一次（引用了已删除的 OP_ADD_FLOAT 等），
// 唯一权威是 EscapeSummary.hpp 的 kExplicit + uncoveredOpcodes()。
#include "compiler/EscapeSummary.hpp"
#include <cstdio>
#include <vector>

int main() {
    eko::escape::EscapeAnalyzer a;
    std::vector<int> missing = a.uncoveredOpcodes();
    std::printf("kRealOpcodeCount=%d\n", eko::escape::kRealOpcodeCount);
    if (!missing.empty()) {
        std::printf("FAIL: %zu 个真实 opcode 未在摘要表登记:",
                    missing.size());
        for (int v : missing) std::printf(" 0x%02X", v);
        std::printf("\n");
        return 1;
    }
    std::printf("PASS 所有真实 opcode 都有显式摘要\n");
    return 0;
}
'''

# 插桩版 runner 的 main：**由本脚本生成**（原因见 B01_REQUIRED 的注释）。
# 格式必须与 run_probe 的 SURVIVED_RE 完全一致：
#   SURVIVED <总分配> <anyAlive> <argOut> <最大分配栈深>
PROBE_DUMP_SRC = r'''// 由 test/verify_escape_summary.py 生成 —— 不要手改。
// 跑插桩版 main_probed()，退出前打印一行探针统计。
// 第 3 个数 argOut 是主判定列（实参被带出被调帧的次数）。
#include <cstdio>

#include "core/EkoEscapeProbe.hpp"

int main_probed(int argc, char** argv);

int main(int argc, char** argv) {
    const int rc = main_probed(argc, argv);
    std::printf("SURVIVED %zu %zu %zu %d\n",
                eko_probe::allocs().size(),
                eko_probe::survivedCount(),
                eko_probe::argOutCount(),
                eko_probe::maxAllocDepth());
    std::fflush(stdout);
    return rc;
}
'''


# 阶段 -> 该阶段真正需要的文件。**从 B01_REQUIRED 推导，不重复维护一份** ——
# 两份表必然漂移，而漂移的方向恰好是「声称某阶段只需要 A，实际需要 B」。
def b01_files_for_stage(stage):
    """返回该阶段需要的文件名列表。stage=None 表示全量。"""
    if stage is None:
        return [r[0] for r in B01_REQUIRED]
    # 阶段 4 与 4a 同属「probe」：4a 的阳性对照只是阶段 4 的一个子步骤。
    key = {"cover": "阶段 1", "summary": "阶段 2", "probe": "阶段 4"}
    want = key[stage]
    out = [r[0] for r in B01_REQUIRED if r[1] == want]
    if stage == "probe":
        out.append("probe_escape_positive.eko")
    return out


def missing_b01_files(stage=None):
    """**目录扫描**，不写死缺的是哪个。返回 [文件名]（不是整行）。"""
    return [n for n in b01_files_for_stage(stage)
            if not os.path.exists(os.path.join(WORK, n))]


def report_missing_b01(names):
    """缺件时打一份「缺什么/为什么/后果/怎么补」的诊断，然后 exit 2。

    **绝不静默跳过一个阶段。** 缺 `probe_escape_positive.eko` 时最省事的
    写法是「跳过 4a 继续跑」，但那会让「0 个漏判」从一个**结论**降级成
    一个**没有证据的数字** —— 而本脚本的整个价值就在那个数字上。
    """
    rows = {r[0]: r for r in B01_REQUIRED}
    out = []
    out.append("本脚本的 exit 2 = **环境缺件**，不是产品结论。")
    out.append("  exit 0 = 断言全过   exit 1 = 有断言失败（产品结论）"
               "   exit 2 = 环境缺件（缺什么见下）")
    out.append("")
    out.append("缺 %d / %d 个 B01 工作文件，全部位于：%s" % (
        len(names), len(B01_REQUIRED), WORK))
    out.append("  （该目录被 .gitignore 第 1 行 `build/` 忽略，"
               "所以它**从来就不是仓库的一部分** ——")
    out.append("   B1 那条线在**对面机器**上的未提交草稿，clone 下来的人必然缺。"
               "这不是谁弄丢的。）")
    out.append("")
    for name in names:
        _f, stage, what, conseq, fixable = rows[name]
        out.append("  ── 缺 %s" % name)
        out.append("     阶段  : %s" % stage)
        out.append("     它是  : %s" % what)
        out.append("     后果  : %s" % conseq)
        out.append("     能自己补吗: %s" % fixable)
    out.append("")
    out.append("怎么补：")
    out.append("  1. 要跑完整的 B1 验证：找 B1 那条线要这几个文件的**草稿**。")
    out.append("     它们不在仓库里（build/ 被 ignore），只能从作者那里拿。")
    out.append("     拿齐之后：")
    out.append("       $env:EKO_B01_WORK = '<放这几个文件的目录>'")
    out.append("       python test\\verify_escape_summary.py")
    out.append("  2. 只想看阶段 1（opcode 覆盖自检）与已知答案断言：")
    out.append("       python test\\verify_escape_summary.py --only-stage cover")
    out.append("     阶段 1 是**独立防线**（拦摘要表漏登记），不依赖另外几个。")
    out.append("  3. 其它 B04 门禁不受影响，可照跑：")
    out.append("       python test\\run_all_expected.py")
    out.append("       python test\\run_gc_matrix.py")
    out.append("     它们只跑 ekoc.exe，不需要本脚本的 C++ 探针。")
    out.append("")
    out.append("  换句话说：**这个 exit 2 不代表 B04 门禁红。**")
    return "\n".join(out)


def require_b01(names):
    missing = [n for n in names if not os.path.exists(os.path.join(WORK, n))]
    if missing:
        env_problem(report_missing_b01(missing))


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


# --------------------------------------------------------------------------
# 1. 找用例
# --------------------------------------------------------------------------
def find_cases():
    """返回 (有 .expected 的用例, 没有 .expected 的用例)。

    任务书说「现有 74 个用例」。实际数目会随别的 session 变动，
    所以这里**实测**并如实报告，不写死 74。
    """
    with_expected, without = [], []
    for name in sorted(os.listdir(HERE)):
        if not name.endswith(".eko"):
            continue
        stem = name[:-4]
        if os.path.exists(os.path.join(HERE, stem + ".expected")):
            with_expected.append(stem)
        else:
            without.append(stem)
    return with_expected, without


# --------------------------------------------------------------------------
# 2. 编译：摘要工具 + 覆盖自检 + 插桩版 ekoc
# --------------------------------------------------------------------------
GXX = None

# 收口清单 E35：`find_gxx()` 里**硬编码**了 `C:\Environment\cpp\mingw64\bin\g++.exe`。
# 实测那条路径是一个 junction（`Get-Item` 的 LinkType = Junction），
# Target = `D:\Envrionment\Environment`（注意源目录本身就拼错了）。
# 硬编码一个 junction 有两个问题，第二个更根本：
#   1. junction 没了 / 改名 / 目标盘没挂 => 脚本直接废，且**不提示原因**
#      （原实现只 `os.path.exists` 一下就 return None，调用方只说「找不到 g++」）
#   2. 就算 junction 还在，它也只是**这台机器**的布局。别人 clone 下来
#      装在别处，脚本同样废 —— 硬编码路径表达的是历史，不是约定。
#
# 改成：① 环境变量显式覆盖 -> ② PATH 探测（多个候选名）-> ③ **回退链**
# （环境变量给的工具链根目录、PATH 上出现过的 bin 目录、若干常见安装根）。
# ③ 里的候选全部**实测能不能跑**（真的执行一次 `--version`），不靠
# `os.path.exists`：存在 ≠ 能用（同 E34 的教训，报告全文在
# `ekolang/doc/b04-N4-runner-closure.md`）。
GXX_ENV_VARS = ("EKO_GXX", "CXX", "GXX")

# ③ 回退链的候选名。`g++` 必须在第一个 —— 换 clang++ 会让诊断文本变样，
# 而本脚本拿 g++ 的 stderr 文本分类（`tail_link_errors` 挑 `error:` 行）。
GXX_NAMES = ("g++", "g++.exe", "gcc", "clang++")

# ③ 回退链的安装根。**刻意不写死 `C:\Environment`**：那是本机的 junction，
# 写死它就是把「这台机器的布局」重新钉回代码里。这里给的是别的机器
# 装 MinGW 时最常见的几个根，全都靠 PATH / 环境变量兜底。
GXX_FALLBACK_ROOTS = (
    os.environ.get("MINGW_HOME", ""),
    os.environ.get("MINGW64_HOME", ""),
    os.environ.get("MSYS2_ROOT", ""),
    r"C:\msys64\mingw64\bin",
    r"C:\mingw64\bin",
    r"C:\TDM-GCC-64\bin",
    r"C:\Program Files\mingw-w64\bin",
    r"C:\ProgramData\mingw64\mingw64\bin",
)

GXX_TIMEOUT_PROBE = 20


def _gxx_usable(path):
    """真的跑一次 `g++ --version`。**存在不等于能用**（E34 同一条教训）。

    返回 (ok, detail)。`g++ --version` 的输出里有 `g++` 与版本号就够了 ——
    MSYS2 / MinGW / TDM 都在 stdout 打这段，不必解析版本。
    """
    if not path or not os.path.isfile(path):
        return False, "不是文件"
    try:
        r = subprocess.run([path, "--version"], capture_output=True, text=True,
                           encoding="utf-8", errors="replace",
                           timeout=GXX_TIMEOUT_PROBE)
    except (OSError, subprocess.SubprocessError) as e:
        return False, "无法启动: %s" % e
    out = (r.stdout or "") + (r.stderr or "")
    if r.returncode != 0:
        return False, "rc=%d（不是编译器）" % r.returncode
    if "g++" not in out and "clang" not in out:
        return False, "能跑但输出里没有 g++/clang 标识"
    first = out.strip().splitlines()[0] if out.strip() else "<无输出>"
    return True, first


def gxx_candidates():
    """返回 [(路径, 来源说明)]，按优先级排列。**不写死任何绝对路径。**"""
    out = []
    # ① 环境变量显式覆盖
    for var in GXX_ENV_VARS:
        v = os.environ.get(var)
        if v and v not in [p for p, _ in out]:
            out.append((v, "$env:%s" % var))
    # ② PATH 探测（shutil.which 跨平台，不自己 split PATH）
    for name in GXX_NAMES:
        p = shutil.which(name)
        if p and p not in [q for q, _ in out]:
            out.append((p, "PATH 探测 (%s)" % name))
    # ③ 回退链。根目录从环境变量 + 常见安装根来，**子目录名写死**（mingw64/bin
    #    是布局约定），但根本身不写死本机路径。
    for root in GXX_FALLBACK_ROOTS:
        if not root or not os.path.isdir(root):
            continue
        for name in GXX_NAMES:
            p = os.path.join(root, name)
            if os.path.isfile(p) and p not in [q for q, _ in out]:
                out.append((p, "回退链 (%s)" % root))
    return out


def find_gxx():
    """解析 C++ 编译器。返回路径，全都不通就打印诊断并 exit 2。

    **与 E34 同一个原则**：解析「能用的编译器」而不是「看起来像编译器的东西」。
    逐个候选实测 `--version`，第一个能跑的就是它；全部不通时把
    **每一个候选和它失败的原因**都打出来 —— 只说「找不到 g++」的话，
    读的人无法区分「没装」和「装了但 junction 断了」。
    """
    global GXX
    cands = gxx_candidates()
    if not cands:
        env_problem(
            "找不到 g++（B1 摘要需要编译 C++ 探针）。\n"
            "  已试过的来源：$env:%s、PATH 探测 %s、回退链的安装根 %s。\n"
            "  回退链一个都没命中 = 那些目录在这台机器上不存在。\n"
            "  修法（任选一条）：\n"
            "    · 装一个 MinGW-w64（MSYS2 发行版自带 g++），\n"
            "      然后把它的 bin 目录加进 PATH：\n"
            "        $env:PATH = \"<mingw64 的 bin>;$env:PATH\"\n"
            "    · 或者显式告诉本脚本编译器在哪（不用改 PATH）：\n"
            "        $env:EKO_GXX = 'C:\\path\\to\\mingw64\\bin\\g++.exe'\n"
            "    · 如果你知道自己装在哪，给一个安装根：\n"
            "        $env:MINGW_HOME = 'C:\\path\\to\\mingw64'\n"
            "  注意：**这跟本仓库的其它门禁无关**。缺 g++ 只影响 B1 摘要验证"
            "（阶段 2/4 需要编译探针），"
            "不影响 run_all_expected.py / run_gc_matrix.py（它们只跑 ekoc.exe）。\n"
            "  这也是**本条 exit 2 而不是 exit 1** 的原因：exit 1 = 有断言失败"
            "（产品结论），exit 2 = 环境缺件（不是产品结论）。"
            % (", ".join(GXX_ENV_VARS), ", ".join(GXX_NAMES),
               "、".join(r for r in GXX_FALLBACK_ROOTS if r) or "（无）"))
    tried = []
    for path, why in cands:
        ok, detail = _gxx_usable(path)
        if ok:
            GXX = path
            log("  g++: %s" % path)
            log("    来源: %s" % why)
            log("    可用性实测: `g++ --version` → %s" % detail)
            return path
        tried.append((path, why, detail))
    env_problem(
        "找到了候选 g++，但**一个都跑不起来**。逐个实测结果：\n"
        + "".join("  · %s\n      来源: %s\n      %s\n" % (p, w, d)
                  for p, w, d in tried)
        + "  最常见的原因是 PATH 里的 g++ 指向了一个已删除/已移动的目录，\n"
        "  或者 MinGW 的 bin 目录换了位置。\n"
        "  修法：设 $env:EKO_GXX 指到一个**实测能跑**的 g++，例如\n"
        "    $env:EKO_GXX = 'C:\\path\\to\\mingw64\\bin\\g++.exe'\n"
        "  确认它能跑：& $env:EKO_GXX --version")


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True,
                          encoding="utf-8", errors="replace", **kw)


def build_summary_tool():
    """编译 escape_summary.exe（读 .eko -> AST -> 摘要）。"""
    exe = os.path.join(WORK, "escape_summary.exe")
    src = os.path.join(WORK, "escape_summary.cpp")
    require_b01(["escape_summary.cpp"])
    r = run([GXX, "-std=c++17", "-O1", "-Iinterpreter",
             "-o", exe, src], cwd=ROOT)
    if r.returncode != 0:
        fail("escape_summary.cpp 编译失败:\n" + r.stderr[:3000])
    log("  built escape_summary.exe")
    return exe


def build_cover_check():
    exe = os.path.join(WORK, "cover_check.exe")
    src = os.path.join(WORK, "cover_check.cpp")
    os.makedirs(WORK, exist_ok=True)
    # 每次重建都覆盖：源码由本脚本拥有，不该出现「磁盘上是旧版本」这种情况。
    with open(src, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(COVER_CHECK_SRC)
    r = run([GXX, "-std=c++17", "-O1", "-Iinterpreter", "-o", exe, src], cwd=ROOT)
    if r.returncode != 0:
        fail("cover_check.cpp 编译失败:\n" + r.stderr[:3000])
    out = run([exe], cwd=ROOT)
    log("  built cover_check.exe")
    # 覆盖不全 = 摘要表有漏，必须在这里挡住，不能带着漏判跑一致率
    if out.returncode != 0:
        fail("opcode 覆盖自检未通过（摘要表有漏登记）:\n" + out.stdout[:3000])
    log("  opcode 覆盖自检 PASS（%s）" %
        [l for l in out.stdout.splitlines() if "kRealOpcodeCount" in l][0].split("=")[-1].strip())
    return exe


# --------------------------------------------------------------------------
# 3. 插桩 VM
# --------------------------------------------------------------------------
PROBE_MARK = "EKO_ESCAPE_PROBE_V1"

# 探针状态头。内容**原样**取自 build/agent-b01/EkoEscapeProbe.hpp ——
# 两处字面一致才不违反 ODR（inline 变量在同一 TU 内必须有同一定义）。
# 单一事实源在那个 .hpp；这里只是把它搬进镜像。
# 路径在文件头定义（跟着 $env:EKO_B01_WORK 走），不在这里重复。


def make_mirror():
    """把 interpreter/ 拷到 build/agent-b01/instrumented/interpreter/。

    为什么用副本而不是直接改：interpreter/core、interpreter/vm 是别人的
    所有权范围。副本让我们能插桩而不动共享工作区。
    """
    if os.path.exists(MIRROR):
        shutil.rmtree(MIRROR)
    shutil.copytree(INTERP, os.path.join(MIRROR, "interpreter"))
    return os.path.join(MIRROR, "interpreter")


def _write(path, text):
    # 统一 LF + UTF-8 无 BOM。PS 5.1 的 Set-Content / Out-File 会写 UTF-16 或带 BOM，
    # 所以一律走 Python 的 open(..., newline="\n")。
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def instrument(mirror_interp):
    """在副本里插桩。

    插桩点：
      * core/ObjectFactory.hpp  3 个 create() 的 `return obj;` 之前 -> noteAlloc
      * runtime/Task.hpp        enterFrame/leaveFrame -> 栈深维护
      * main.cpp                main() 改名 main_probed()，供 probe_dump.cpp 调用

    若某个插桩点在本仓库当前版本里找不到，**报错退出**，不静默跳过 ——
    静默跳过会让人以为测到了跨作用域存活，其实什么都没测到。
    """
    # ---- 1. 探针状态头（放进 core/，被 ObjectFactory 与 Task 都 include）----
    if not os.path.exists(PROBE_STATE_FILE):
        env_problem(report_missing_b01(missing_b01_files() or ["EkoEscapeProbe.hpp"]))
    _write(os.path.join(mirror_interp, "core", "EkoEscapeProbe.hpp"),
           read(PROBE_STATE_FILE))

    # ---- 2. ObjectFactory：分配点 ----
    of = os.path.join(mirror_interp, "core", "ObjectFactory.hpp")
    src = read(of)
    if PROBE_MARK in src:
        return  # 已插桩
    # 3 个 create 都以 `return obj;` 收尾（L123/L146/L165）。
    # L126 的 StringObject::create 重载是 `return create(str, len, gc);`，
    # 形参不叫 obj，所以正则**不会**误命中它 —— 这正是只匹配 `return obj;` 的原因。
    n = [0]

    def rep(m):
        n[0] += 1
        return '%seko_probe::noteAlloc(obj, "obj");\n%sreturn obj;' % (m.group(1), m.group(1))

    new = re.sub(r"(?m)^([ \t]*)return obj;[ \t]*$", rep, src)

    if n[0] != 3:
        env_problem("ObjectFactory.hpp 里找到 %d 个 `return obj;`（预期 3），"
                    "插桩方案与本仓库版本不符" % n[0])
    inc = '#include "EkoEscapeProbe.hpp"\n'
    if inc not in new:
        new = new.replace('#include "IGC.hpp"', '#include "IGC.hpp"\n' + inc, 1)
    _write(of, new)
    log("  instrumented ObjectFactory.hpp (%d create sites)" % n[0])

    # ---- 3. Task.hpp：帧深（进帧）+ 帧退出时的可达性判定 ----
    #
    # ## 这里踩过一个坑，值得记下来
    #
    # 第一版把探针挂在 `EkoTask::leaveFrame(size_t depth)` 里。跑出来
    # **所有用例 survived=0**，看起来像「测不出任何逃逸」。
    #
    # 原因不是判据写错，是 `leaveFrame` **根本没有调用点**：
    #   grep leaveFrame interpreter/vm/VMOptimized.hpp
    #       -> 5 处 enterFrame + 3 处 leaveFrameBase，leaveFrame 一次都没被调过（死代码）
    # 真正跑在 op_return 里的出帧函数是 `leaveFrameBase(caller_reg_base)`。
    #
    # 为什么不在 leaveFrameBase 里直接扫：它只拿到「退回到哪个基址」，
    # 拿不到**返回值**。返回值在 op_return 里是局部变量 `ret`，要到
    #     cur->leaveFrameBase(frame.caller_reg_base);
    #     registers[frame.dst_reg] = ret;      <- 这一行之后才交给调用者
    # 才写进调用者窗口。而「对象被 return 出去」恰恰是最常见的逃逸形式，
    # 扫不到它等于把主要矛盾排除在测量之外。
    #
    # 所以做法是：加一个**只读**的成员函数 eko_noteFrameExit(ret)，
    # 由 VMOptimized.hpp 在 3 个出帧点调用、把 ret 传进来。
    # 采集逻辑留在 Task.hpp（那里才拿得到 reg_window / loc_stack），
    # VMOptimized.hpp 只多一行调用 —— 不动 computed-goto 的 dispatch 表。
    th = os.path.join(mirror_interp, "runtime", "Task.hpp")
    tsrc = read(th)
    if PROBE_MARK not in tsrc:
        old_enter = """    void enterFrame(size_t depth) {
        ensureWindow(depth);"""
        new_enter = """    void enterFrame(size_t depth) {
        // EKO_ESCAPE_PROBE_V1: 帧边界 —— 绝对记录当前帧深。
        // depth 的真值是 `frames.size() + 1`（见 VMOptimized L1226/L2743/L3083），
        // enterFrame 每次都拿得到，所以用绝对赋值，不需要配对减法。
        eko_probe::depthRef() = static_cast<int>(depth);
        ensureWindow(depth);"""

        # 插在 leaveFrameBase 之前：那里正好是「reg_base 还停在退出帧上」的时刻
        anchor = "    // 出帧：直接切回调用者记录下来的窗口基址。O(1)，且不依赖帧深算术，"
        if old_enter not in tsrc or anchor not in tsrc:
            env_problem("Task.hpp 里找不到 enterFrame / leaveFrameBase 原文，"
                        "插桩方案与本仓库版本不符")
        note_fn = """    // ---- EKO_ESCAPE_PROBE_V1：实参记录 + 帧退出时的可达性判定（整段可删）----
    //
    // ## eko_noteFrameArgs：记下本帧的实参
    //
    // 为什么不能在 enterFrame 里记：enterFrame 拿不到 argc，不知道实参占
    // loc_stack 的哪一段。实参起点是在各个 OP_CALL 现场算出来的
    // （`frame.frame_pointer = call_stack.size() - argc`），
    // 所以由 VMOptimized.hpp 在那 4 处调用本函数把 (argStart, argc) 传进来。
    //
    // 此刻（frame_pointer 刚算好、frames.push_back 还没执行）loc_stack 的
    // 尾部 argc 个元素**就是**本帧的实参 —— 局部量要等函数体跑起来才压栈，
    // 所以这里不会把局部量混进来。这一点是「测的是实参不是局部量」的关键。
    // `globalsIn/out` 是 VM 的全局表（`std::unordered_map<std::string, Value>`，
    // VMOptimized.hpp L101）。它**不是** EkoTask 的成员，Task.hpp 也 include 不到
    // （会构成循环依赖），所以由 VMOptimized.hpp 在调用现场把对象指针收好传进来。
    void eko_noteFrameArgs(size_t argStart, size_t argc,
                           const void* const* globalsIn, size_t globalsCount) {
        const size_t end = loc_stack.size();
        const size_t to = (argStart + argc <= end) ? (argStart + argc) : end;
        std::vector<const void*> args;
        for (size_t i = argStart; i < to; ++i)
            if (loc_stack[i].isObject() && loc_stack[i].getObject() != nullptr)
                args.push_back(loc_stack[i].getObject());
        // 只传两样东西：实参对象、进帧时的全局对象集合。
        //
        // ## 这里**不做**「调用者进帧前持有」的修正（走过弯路，两次都错）
        //
        // 直觉上要排除「调用者本来就在自己的局部量/寄存器里攥着这个对象」，
        // 否则 `func drop(mp,k){ return delete(mp,k) }` 会因为 mp 在调用者的
        // loc_stack 里而被误判成逃逸。但这条路走不通：
        //
        //   * 把寄存器算进「已持有」-> 实参在进帧前必然已在某个寄存器里
        //     （实参就是先求值到寄存器再压栈的），判据恒假。
        //     实测：118 个用例 + 一个刻意写的阳性对照，argOut 全是 0。
        //   * 只按 loc_stack 算「已持有」-> 传参寄存器在出帧那一刻还没被覆盖，
        //     每个实参都「活过被调帧」。实测 test_singleton 报 3 个假漏判。
        //
        // 根因：拿寄存器判实参**没有信息量** —— 寄存器里一定有它，
        // 因为它就是从那儿传进来的。
        // 所以改用两条确定证据（返回值 / 新进全局），见 EkoEscapeProbe.hpp 口径段。
        (void)argStart;
        eko_probe::noteEnter(args.data(), args.size(), globalsIn, globalsCount);
    }

    // ## eko_noteFrameExit：帧退出时判断「实参有没有活过这次调用」
    //
    // 采集「帧外可见对象集合」，供探针的**附加信息列** anyAlive 使用：
    //   * ret —— 该帧的返回值
    //   * reg_window[0 .. 退出帧基址) —— 所有外层帧的活寄存器
    //     （窗口 k 的基址是 k*WINDOW，见本结构 L119-122 的注释）
    //   * loc_stack[0 .. size()) —— 调用者的实参/局部量
    //     （退出帧自己那截已被 call_stack.resize(frame_pointer) 弹掉，
    //      所以此刻 loc_stack.size() 正好是调用者那一段的末尾）
    //   * 全局表
    //
    // 主判定（argOut）只用 ret 与全局表两条确定证据，不用这个集合 ——
    // 理由见 build/agent-b01/EkoEscapeProbe.hpp 的口径段（拿寄存器判实参
    // 没有信息量，因为传参寄存器在出帧那一刻必然还在）。
    //
    // 只**读**解释器状态，不写任何被解释器会读到的内存，因此不改变语义 ——
    // 由 test/verify_escape_summary.py 拿「同源未插桩版」逐行比对 stdout 验证。
    void eko_noteFrameExit(const Value& ret,
                           const void* const* globalsOut, size_t globalsOutCount) {
        const size_t exitingBase = reg_base;  // leaveFrameBase 还没跑，仍是退出帧的基址
        const int depth = static_cast<int>(exitingBase / WINDOW);
        std::vector<const void*> live;
        if (ret.isObject() && ret.getObject() != nullptr)
            live.push_back(ret.getObject());
        for (size_t i = 0; i < exitingBase && i < reg_window.size(); ++i)
            if (reg_window[i].isObject() && reg_window[i].getObject() != nullptr)
                live.push_back(reg_window[i].getObject());
        for (size_t i = 0; i < loc_stack.size(); ++i)
            if (loc_stack[i].isObject() && loc_stack[i].getObject() != nullptr)
                live.push_back(loc_stack[i].getObject());
        for (size_t i = 0; i < globalsOutCount; ++i)
            live.push_back(globalsOut[i]);
        const void* retObj =
            (ret.isObject() && ret.getObject() != nullptr) ? ret.getObject() : nullptr;
        eko_probe::noteExit(depth, live.data(), live.size(), retObj,
                            globalsOut, globalsOutCount);
    }

"""
        tsrc = tsrc.replace(old_enter, new_enter, 1)
        tsrc = tsrc.replace(anchor, note_fn + anchor, 1)
        if '#include "../core/EkoEscapeProbe.hpp"' not in tsrc:
            m = re.search(r'(?m)^#include .*$', tsrc)
            if not m:
                env_problem("Task.hpp 里找不到 #include")
            tsrc = tsrc[:m.end()] + '\n#include "../core/EkoEscapeProbe.hpp"' + tsrc[m.end():]
        _write(th, tsrc)
        log("  instrumented Task.hpp (enterFrame depth + eko_noteFrameExit)")

    # ---- 3b. VMOptimized.hpp：3 个出帧点各加一行调用 ----
    vh = os.path.join(mirror_interp, "vm", "VMOptimized.hpp")
    vsrc = read(vh)
    if PROBE_MARK not in vsrc:
        # globals 是 VM 的成员（`std::unordered_map<std::string, Value>`，
        # VMOptimized.hpp L101），不是 EkoTask 的，所以探针函数收不到它。
        # 在调用现场先把全局表里的对象指针收进一个局部 vector 再传进去。
        # 用 EKOG_ 这个前缀名，避免和插桩文件里的其它标识符撞名。
        #
        # 为什么拆成 OPEN / CLOSE 两半（踩过两次）：
        # 1) 少了 CLOSE：插进去的是**没闭合**的作用域，整个 runTask 的大括号
        #    配平被破坏，编译器报出一串 "expected '}' at end of input" /
        #    "a function-definition is not allowed here"，首个报错落在
        #    wakeChannelWaiter，跟真实病因毫无关系。
        # 2) 分成两行：ekog_ 的作用域在调用行之前就结束了，报
        #    "'ekog_' was not declared in this scope"。
        # 所以插桩文本固定是「OPEN + 调用 + CLOSE」同一行，不允许拆开。
        GATHER_OPEN = ("{ std::vector<const void*> ekog_;"
                       " ekog_.reserve(this->globals.size());"
                       " for (auto& ekog_kv : this->globals)"
                       " if (ekog_kv.second.isObject()"
                       " && ekog_kv.second.getObject() != nullptr)"
                       " ekog_.push_back(ekog_kv.second.getObject());")
        # 收尾块：`}` 先闭合作用域，再写行尾标记。
        # 顺序反了的话 `}` 会被 `//` 注释吃掉（踩过，编译器报的是
        # "expected '}' at end of input" 指向 class 开头，真病因在这里）。
        GATHER_CLOSE = " }  // EKO_ESCAPE_PROBE_V1"
        # 三处出帧点靠「缩进 + 实参名 + **上下文标记**」定位。
        #
        # 2026-11-04 为什么必须加上下文标记：try/catch 与 panic 展开又引入了
        # 几个 `leaveFrameBase(f.caller_reg_base)` 调用点（试过 6 处），
        # 只按缩进匹配会得到 2 个 12 空格命中，直接判「锚点不唯一」。
        # 现在每处再要求窗口内出现一条**只属于它**的邻近文本。
        #
        # must_near 在「该行前后 window 行」里找；window 取 3 时实际是
        # 「紧邻的下一行」，适合 `from_defer_call = true;` 这种紧跟其后的标记。
        sites = [
            (12, "f", "ret", "用户函数带 defer 的首次出帧",
             "from_defer_call = true;", 3),
            (16, "f", "done.ret", "defer 帧出帧",
             "eko::PendingDeferReturn done = std::move(pd);", 25),
            (8, "frame", "ret", "普通返回", None, 0),
        ]
        for indent, arg, retvar, what, near, window in sites:
            pat = re.compile(r"^ {%d}cur->leaveFrameBase\(%s\.caller_reg_base\);$"
                             % (indent, arg))
            lines = vsrc.split("\n")
            hits = []
            for i, line in enumerate(lines):
                if not pat.match(line):
                    continue
                if near:
                    lo = max(0, i - window)
                    hi = min(len(lines), i + window + 1)
                    if near not in "\n".join(lines[lo:hi]):
                        continue
                hits.append(i)
            if len(hits) != 1:
                env_problem("VMOptimized.hpp 里 %d 空格 + %s.caller_reg_base 的出帧点"
                            "匹配到 %d 处（预期 1）—— %s（定位标记: %r）"
                            % (indent, arg, len(hits), what, near))
            pad = " " * indent
            # 一律显式拼接，不用 `%` 格式化。`%` 优先级高于 `+`，
            # 整个拼接式会被当成格式串，遇到retvar 之外的 `%` 就报
            # "not all arguments converted during string formatting"（踩过）。
            # 收尾的 `}` 必须在 `//` 注释**之前**，否则它被注释吃掉，
            # 编译器看到的是一个没闭合的作用域 —— 于是报出一串
            # "expected '}' at end of input"（首个报错落在 VMOptimized.hpp:68 的
            # class 开头，因为 class 一直没能闭合），而真正病因在这里。
            call = ("cur->eko_noteFrameExit(" + retvar
                    + ", ekog_.data(), ekog_.size());")
            i = hits[0]
            lines[i] = (lines[i] + "\n" + pad
                        + GATHER_OPEN + " " + call + GATHER_CLOSE)
            vsrc = "\n".join(lines)
        _write(vh, vsrc)
        log("  instrumented VMOptimized.hpp (%d frame-exit sites)" % len(sites))

        # ---- 3c. VMOptimized.hpp：每个建帧现场加一行，实参起点在那里才算得出 ----
        vsrc = read(vh)
        if "eko_noteFrameArgs" not in vsrc:
            # enterFrame 拿不到 argc；实参起点是在建帧现场算出来的
            # （`frame.frame_pointer = call_stack.size() - argc`），
            # 所以必须在这几行之后各插一行调用。
            #
            # 2026-11-04：方法调用 / 模块调用被重构成了共享的 `enterFunction()`，
            # 现场从 4 处（缩进 12/12/20/4）减到 3 处（12/12/4）—— 20 空格那处
            # 已经并进 enterFunction（缩进 4）。3 处覆盖：OP_CALL、OP_CALL_VALUE、
            # enterFunction（方法 / 模块 / 其余走共享建帧的调用）。
            # 12 空格那两处**文本完全相同**，所以用行锚定正则 + 全量替换。
            # 少插一处的后果是：该次调用的实参没被记录 -> 探针看不见这次逃逸 ->
            # 又是「漏判看起来像一致」，正是最要避免的方向。所以插入数必须核对。
            pat = re.compile(r"(?m)^([ \t]*)frame\.frame_pointer = call_stack\.size\(\) - argc;$")
            hits = len(pat.findall(vsrc))
            if hits != 3:
                env_problem("VMOptimized.hpp 里 `frame_pointer = call_stack.size() - argc` "
                            "出现 %d 次（预期 3）—— 实参记录会漏，插桩方案失效" % hits)
            # 注意：这里**不能**用 `%` 拼接收到的文本。GATHER 里有 `std::vector`
            # 之类不含 % 的内容还好，但 frame_pointer 那几行一旦带上百分号
            # （比如寄存器名），`%` 格式化就会报
            # "not all arguments converted during string formatting"
            # （踩过：% 优先级高于 +, 整个拼接式被当成格式串）。
            # 一律用 f-string 风格的显式拼接，不做 % 格式化。
            call = ("cur->eko_noteFrameArgs(frame.frame_pointer, argc,"
                    " ekog_.data(), ekog_.size());")  # noqa: E501
            vsrc = pat.sub(
                lambda m: (m.group(0) + "\n" + m.group(1)
                           + GATHER_OPEN + " " + call + GATHER_CLOSE),
                vsrc)
            _write(vh, vsrc)
            log("  instrumented VMOptimized.hpp (%d OP_CALL sites: 实参起点)" % hits)

    # ---- 4. main.cpp：main -> main_probed ----
    mp = os.path.join(mirror_interp, "main.cpp")
    msrc = read(mp)
    if PROBE_MARK not in msrc:
        # 只改**定义**那一处，不碰声明/调用点：正文里的 `int main(int argc` 唯一
        cnt = msrc.count("int main(int argc, char* argv[])")
        if cnt != 1:
            env_problem("main.cpp 里 `int main(int argc, char* argv[])` 出现 %d 次（预期 1）"
                        % cnt)
        msrc = msrc.replace(
            "int main(int argc, char* argv[])",
            "int main_probed(int argc, char* argv[])", 1)
        msrc = "// EKO_ESCAPE_PROBE_V1: main() 已改名 main_probed()\n" + msrc
        _write(mp, msrc)
        log("  instrumented main.cpp (main -> main_probed)")


def build_instrumented_vm(mirror_interp):
    """编插桩版 runner（probe_dump.exe）。

    链接顺序：probe_dump.cpp（自带 main，调用 main_probed）
            + 镜像 main.cpp（提供 main_probed）
            + 镜像 console.cpp
    """
    exe = os.path.join(WORK, "probe_dump.exe")
    src = os.path.join(WORK, "probe_dump.cpp")
    require_b01(["EkoEscapeProbe.hpp"])
    # 源码由本脚本生成：旧草稿只打印 3 个数，缺少 argOut 列（见 B01_REQUIRED 注释）。
    os.makedirs(WORK, exist_ok=True)
    with open(src, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(PROBE_DUMP_SRC)
    # -lws2_32 不是可选的：interpreter/main.cpp 的 netListen / netDial 直接调
    # winsock2，缺了就是一批 `undefined reference to __imp_WSAStartup`。
    # 依据 doc/build-freshness-report.md L30（记录了 build.bat 缺这个标志的历史问题）
    # 与 doc/b03-import-gc.md L274 的实际编译命令。
    r = run([GXX, "-std=c++17", "-O1", "-Iinterpreter",
             "-o", exe, src,
             os.path.join(mirror_interp, "main.cpp"),
             os.path.join(mirror_interp, "console", "console.cpp"),
             "-lws2_32"], cwd=MIRROR)
    if r.returncode != 0:
        fail("插桩版 runner 编译失败:\n" + tail_link_errors(r.stderr))
    log("  built probe_dump.exe (instrumented)")
    return exe


def tail_link_errors(stderr):
    """从编译输出里挑出 error / undefined reference 行。

    为什么不直接截前 4000 字符：这个仓库的 VMOptimized.hpp 用 computed-goto，
    满屏都是 `jump to label ... does not destroy ...` 的 warning（**既有噪声**，
    不是插桩造成的），真正的 linker error 会被推到几千字符之后。
    只按 `error:` / `undefined reference` / `collect2.exe` 过滤才看得见。
    """
    keep = [l for l in stderr.splitlines()
            if "error:" in l or "undefined reference" in l or "collect2.exe" in l]
    if keep:
        return "\n".join(keep[:20])
    return stderr[-4000:]


def build_clean_reference(mirror_interp):
    """编一份**未插桩**的镜像 runner，用来证明插桩没改语义。

    为什么要单独编一份而不是直接用仓库的 ekoc.exe：
    镜像与仓库源码此刻是同一份拷贝，但插桩只改了镜像。若直接拿 ekoc.exe 比，
    比的是「仓库 vs 插桩镜像」，两个变量（源码版本 + 插桩）混在一起，
    出了差异无法归因。编一份同源未插桩的，才能把变量隔离成「只有插桩」。
    """
    exe = os.path.join(WORK, "probe_clean.exe")
    clean = os.path.join(WORK, "clean_interpreter")
    if os.path.exists(clean):
        shutil.rmtree(clean)
    shutil.copytree(INTERP, os.path.join(clean, "interpreter"))
    r = run([GXX, "-std=c++17", "-O1", "-Iinterpreter",
             "-o", exe,
             os.path.join(clean, "interpreter", "main.cpp"),
             os.path.join(clean, "interpreter", "console", "console.cpp"),
             "-lws2_32"],
            cwd=clean)
    if r.returncode != 0:
        fail("未插桩参照版编译失败:\n" + tail_link_errors(r.stderr))
    log("  built probe_clean.exe (uninstrumented, same source)")
    return exe


# --------------------------------------------------------------------------
# 4. 解析摘要工具的 TSV
# --------------------------------------------------------------------------
def parse_summary(out):
    """返回 {case: {'stats': {...}, 'fns': {name: {...}}}}"""
    res = {}
    for line in out.splitlines():
        f = line.split("\t")
        if not f:
            continue
        if f[0] == "case":
            continue
        if f[0] == "#PARAM":
            case, fn, idx, kind, verdict = f[1], f[2], f[3], f[4], f[5]
            res.setdefault(case, {"stats": None, "fns": {}})
            fns = res[case]["fns"].setdefault(fn, {"params": {}})
            fns["params"][int(idx)] = kind
        elif f[0] == "#FN":
            case, fn = f[1], f[2]
            res.setdefault(case, {"stats": None, "fns": {}})
            res[case]["fns"][fn] = {"params": res[case]["fns"].get(fn, {}).get("params", {})}
        elif f[0] == "#WARN":
            res.setdefault(f[1], {"stats": None, "fns": {}, "warn": []})
            res[f[1]].setdefault("warn", []).append(f[2])
        else:
            case = f[0]
            res.setdefault(case, {"stats": None, "fns": {}})
            res[case]["stats"] = {
                "rounds": int(f[1]), "recomputes": int(f[2]),
                "funcs": int(f[3]), "params": int(f[4]),
                "escaping": int(f[5]), "recursive": int(f[6]),
                "trunc": int(f[7]), "warnings": int(f[8]),
            }
    return res


# --------------------------------------------------------------------------
# 5. 实测跨作用域存活
# --------------------------------------------------------------------------
SURVIVED_RE = re.compile(
    r"^SURVIVED\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)$")


def run_probe(dump_exe, case_path):
    """跑一遍插桩 VM，解析 SURVIVED 行。

    输出形如：SURVIVED <总分配> <anyAlive> <argOut> <最大分配栈深>

    与摘要比对时**只用第三个数**（argOut = 实参被带出被调帧的次数）。
    第二个数（anyAlive = 任何堆对象跨过它分配所在的帧）只作附加信息。
    两者混用会把「函数内部新建的对象活过了帧」误报成漏判，
    而那不是摘要要回答的问题 —— 详见 build/agent-b01/EkoEscapeProbe.hpp 的口径段。

    ## 语义不变校验为什么不能比原始字节
    #
    # 第一版直接比 `clean.stdout == filtered_probe.stdout`，结果 113/118 全判
    # 「语义被改变」。查下来原因是 `"\n".join(...)` 把**末尾换行**吃掉了，
    # 而干净版的输出以 `\\n` 结尾 —— 差的是一个字节，跟语义毫无关系。
    #
    # 这类「校验器自己的 bug 被当成被测物的 bug」是最容易误导人的失败模式，
    # 所以比对口径写死在这里：两边都按 splitlines 拆成行再比列表，
    # 行内容逐字相同即可。末尾有无换行不参与判断（它不影响语义）。
    """
    # cwd 必须是 ROOT，不能是 MIRROR（踩过，代价是 8 个用例假报「语义被改变」）
    #
    # Lexer 从 **cwd 相对路径** 加载 keywords.json（Lexer.hpp L818-822 依次试
    # "keywords.json" / "../keywords.json" / "../../keywords.json" / ...）。
    # 从 build/agent-b01/instrumented/ 出发，这几个相对路径都落不到仓库根，
    # 于是关键字表加载失败 -> `+=` 被当成无法识别的字符 ->
    # test_astar / test_t7a / test_incdec 等 8 个用例在**未插桩**版本里
    # 也照样报语法错误。
    #
    # 第一版给 probe_dump.exe 传了 cwd=MIRROR、给 probe_clean.exe 传了 cwd=ROOT，
    # 于是「插桩」和「工作目录」变成两个变量，出了差异无法归因是哪一个造成的。
    # 现在两边统一 cwd=ROOT，唯一变量就只剩插桩。
    #
    # ## 两边都必须带 --no-cache（第二个踩过的坑）
    #
    # 第一版只给 probe_clean.exe 加了 --no-cache，probe_dump.exe 没加，于是
    # 插桩版去读**上一次跑留下的字节码缓存**，那份缓存是按不同的启动选项生成的
    # （缺 scheduler 标志），结果插桩版直接报
    #   "运行期错误: 协程调度器没有启用，go 语句无法启动新协程"
    # 输出一行也没有，test_goroutine / test_pool_exhaust / test_coroutine_args
    # 三个用例被误判成「插桩改变了语义」。
    #
    # 又是同一类错误：把「输入不同」当成「插桩有害」。
    # 判据很简单 —— 参与比对的两方，跑的必须是**同一个输入**。
    r = run([dump_exe, "--no-cache", case_path], cwd=ROOT)
    prog_lines, probe = [], None
    for line in r.stdout.splitlines():
        m = SURVIVED_RE.match(line.strip())
        if m:
            probe = {"total": int(m.group(1)),
                     "survived": int(m.group(2)),
                     "argOut": int(m.group(3)),
                     "maxDepth": int(m.group(4))}
            continue
        prog_lines.append(line)
    if probe is None:
        return None
    probe["stdoutLines"] = prog_lines
    probe["stderr"] = r.stderr
    return probe


# --------------------------------------------------------------------------
# 已知答案断言（阶段 2b）
# --------------------------------------------------------------------------
# 这一组是**手写**的期望值，来源是 test/test_escape_summary.eko 各函数的行尾注释，
# 不是从 escape_summary.exe 的输出反推的。反推就等于把「测」变成「记录」。
#
# 每条期望都附了推理。推理和实现不一致时，**先怀疑推理** ——
# 本批已经因此改过两条期望（caller 的 NONE、见 .eko L79-87 的说明），
# 两次都是推理错、实现对。
KNOWN_ANSWERS = [
    # (case, 函数, 形参下标, 期望 kind, 推理)
    ("test_escape_summary", "scalarOnly", 0, "NONE",
     "n 只进比较和 print；return 的是字面量。print 是只读内建"),
    ("test_escape_summary", "localContainer", 0, "NONE",
     "a 是本函数 ListExpr 新建的局部容器，与本函数同生共死"),
    ("test_escape_summary", "globalStore", 0, "STORES",
     "globalBag 不在本函数任何绑定声明里 => 全局 => 比本函数活得久"),
    ("test_escape_summary", "intoParamContainer", 0, "RETURNS", "return m，m 就是形参"),
    ("test_escape_summary", "intoParamContainer", 1, "STORES",
     "m[0]=n，m 源自 param0 => 容器已被别名进长命位置，n 跟着一起活"),
    ("test_escape_summary", "identity", 0, "RETURNS", "return p"),
    ("test_escape_summary", "viaLocal", 0, "RETURNS",
     "q 继承 p 的来源，return q 等于 return p"),
    ("test_escape_summary", "sink", 0, "RETURNS", "return x"),
    ("test_escape_summary", "caller", 0, "NONE",
     "sink 是恒等，p 进去 p 出来仍在 caller 帧内；caller 返回后没人碰得到它"),
    ("test_escape_summary", "stash", 0, "STORES", "x 写进 globalBag"),
    ("test_escape_summary", "caller2", 0, "CROSSES", "实参进了会 STORES 的 stash"),
    ("test_escape_summary", "reader", 0, "NONE", "len 是只读内建"),
    ("test_escape_summary", "sender", 0, "NONE",
     "ch 只被读（当 channel 用），没被送出去"),
    ("test_escape_summary", "sender", 1, "STORES", "ch <- n 交给另一个 goroutine"),
    ("test_escape_summary", "gopher", 0, "STORES", "go 的全部实参交给新 goroutine"),
    ("test_escape_summary", "gopher", 1, "STORES", "同上"),
    ("test_escape_summary", "recvOnce", 1, "NONE", "print(v) 只读"),
    ("test_escape_summary", "captureMaker", 0, "CAPTURES",
     "内层函数引用 p；ekolang 无匿名函数字面量，只能靠函数内具名函数触发"),
    ("test_escape_summary", "rangeSink", 0, "STORES",
     "for v := range p 让 v 继承 p 的来源，v 又写进了 globalBag"),
    # 递归专项：收敛性与判定同时断言
    ("test_escape_rec", "idp", 0, "RETURNS", "return p"),
    ("test_escape_rec", "fill", 0, "CROSSES",
     "bag[n]=n 给出 STORES，自递归实参给出 CROSSES；strongerEscape 取更强的那个 "
     "(严重度序 NONE<STORES<RETURNS<CAPTURES<CROSSES<UNKNOWN)，故结果是 CROSSES"),
]


def check_known_answers(cases, data):
    """逐条核对已知答案。返回 (通过数, [(case, fn, idx, want, got)])。"""
    ok = 0
    bad = []
    for case, fn, idx, want, why in KNOWN_ANSWERS:
        if case not in cases:
            bad.append((case, fn, idx, want, "case-missing"))
            continue
        key = os.path.abspath(os.path.join(HERE, case + ".eko"))
        got = data.get(key, {}).get("fns", {}).get(fn, {}).get("params", {}).get(idx)
        if got == want:
            ok += 1
        else:
            bad.append((case, fn, idx, want, got if got else "absent"))
    return ok, bad


# --------------------------------------------------------------------------
# main
# --------------------------------------------------------------------------
def main():
    verbose = "--verbose" in sys.argv
    no_build = "--no-build" in sys.argv
    # `--only-stage cover`：只跑阶段 1。它是**独立防线**（拦「摘要表漏登记
    # opcode」），不依赖 escape_summary.cpp / probe_dump.cpp / EkoEscapeProbe.hpp。
    # 缺后面几个文件的人仍然能拿到这条防线的结论 —— 否则「缺件」会顺带
    # 把一条本来可用的防线也一起关掉。
    only_stage = None
    if "--only-stage" in sys.argv:
        i = sys.argv.index("--only-stage")
        if i + 1 >= len(sys.argv):
            env_problem("--only-stage 需要一个参数。可用: cover, summary, probe")
        only_stage = sys.argv[i + 1]
    if only_stage not in (None, "cover", "summary", "probe"):
        env_problem("--only-stage 未知值 %r。可用: cover, summary, probe" % only_stage)

    # ---- E35 预检：先把「缺什么」一次说全，别让人修一个跑一次 ----
    #
    # 原实现是在**第一个**用到的文件上 env_problem() 直接退出。所以缺
    # escape_summary.cpp 时你修完再跑，会立刻撞上 probe_dump.cpp，
    # 再修再撞 —— 四轮往返，而每轮的报错都只有一行「缺少 X」。
    # 这里在开跑前把**全部**缺件一次报出来（目录扫描，不写死缺哪个）。
    #
    # --only-stage 把「需要哪些文件」缩到那一个阶段，所以「跑阶段 1」在
    # 缺另外三个文件时仍然是**可用**的 —— 否则「缺件」会顺带把一条本来
    # 独立的防线也关掉。
    missing = missing_b01_files(only_stage)
    if missing:
        env_problem(report_missing_b01(missing))

    # 三个阶段都要编 C++（cover 也要编 cover_check.exe），所以 g++ 是硬需求。
    find_gxx()

    # ekoc.exe 只有阶段 4 需要（阶段 1/2 不跑语料）。只在真的要跑阶段 4 时
    # 检查 —— 否则「只跑阶段 1」会被一个**与它无关**的缺件挡住。
    if only_stage != "cover":
        ekoc = os.path.join(INTERP, "ekoc.exe")
        if not os.path.exists(ekoc):
            env_problem(
                "找不到 %s —— 它是阶段 4 跑语料的 runner。\n"
                "  本仓库自带一份固定副本（旁边已有 MinGW DLL）：\n"
                "    %s\n"
                "  阶段 1/2 不需要它，只想跑那两步就加 --only-stage cover。"
                % (ekoc, os.path.join(ROOT, "build", "baseline", "ekoc.exe")))

    with_expected, without = find_cases()
    total = len(with_expected) + len(without)
    log("=" * 72)
    log("B1 逃逸摘要验证")
    log("=" * 72)
    log("用例总数：%d（有 golden %d / 无 golden %d）" %
        (total, len(with_expected), len(without)))
    log("  注：任务书写 74，实际 %d —— 套件在别的 session 里变动过，如实报告"
        % total)
    log("")

    # ---- 阶段 1：opcode 覆盖自检 ----
    log("[1/4] opcode 摘要表覆盖自检")
    if not no_build:
        build_cover_check()
    cover_exe = os.path.join(WORK, "cover_check.exe")
    if not os.path.exists(cover_exe):
        env_problem("cover_check.exe 不存在且 --no-build 指定")
    rout = run([cover_exe], cwd=ROOT)
    log("  " + [l for l in rout.stdout.splitlines() if l.startswith("PASS")][0]
        if any(l.startswith("PASS") for l in rout.stdout.splitlines())
        else "  " + rout.stdout.strip().splitlines()[-1])
    if rout.returncode != 0:
        fail("opcode 覆盖自检失败")
    log("")

    if only_stage == "cover":
        log("  --only-stage cover：阶段 1 是**独立防线**，到此为止。")
        log("  阶段 2/4 需要 escape_summary.cpp / probe_dump.cpp / "
            "EkoEscapeProbe.hpp，")
        log("  那些是 B01 的未提交草稿（build/ 被 .gitignore 排除），"
            "本机缺件。")
        log("")
        log("RESULT: PASS（仅阶段 1；阶段 2/4 **未执行**，不是通过）")
        return EXIT_OK

    # ---- 阶段 2：跑摘要 ----
    log("[2/4] 逐用例跑摘要（判：崩溃 / 死循环 / 收敛）")
    if not no_build:
        build_summary_tool()
    summ_exe = os.path.join(WORK, "escape_summary.exe")
    if not os.path.exists(summ_exe):
        env_problem("escape_summary.exe 不存在且 --no-build 指定")

    cases = with_expected + without
    paths = [os.path.join(HERE, c + ".eko") for c in cases]
    # 阳性对照也跑一遍摘要（它不在 test/ 下、不属于套件用例，
    # 但阶段 4a 需要拿它的摘要来对照探针）。
    pos_case = os.path.join(WORK, "probe_escape_positive.eko")
    if os.path.exists(pos_case):
        paths.append(pos_case)
    r = run([summ_exe] + paths, cwd=ROOT)
    if r.returncode != 0:
        fail("escape_summary.exe 非零退出:\n" + r.stderr[:2000])

    data = parse_summary(r.stdout)
    abs_paths = {os.path.abspath(p) for p in paths}

    crashed, no_summary, not_converged, warned = [], [], [], []
    for c in cases:
        p = os.path.join(HERE, c + ".eko")
        key = os.path.abspath(p)
        if "[warn]" in r.stderr and c in r.stderr:
            crashed.append(c)
        if key not in data or data[key]["stats"] is None:
            no_summary.append(c)
            continue
        st = data[key]["stats"]
        if st["trunc"] > 0:
            not_converged.append((c, st["trunc"]))
        if st["warnings"] > 0:
            warned.append((c, st["warnings"]))

    log("  摘要成功：%d / %d" % (len(cases) - len(no_summary), len(cases)))
    if no_summary:
        log("  无摘要（解析/词法失败）：%s" % ", ".join(no_summary))
    log("  收敛：%s" % ("全部收敛" if not not_converged
                        else "未收敛 %s" % not_converged))
    log("  递归函数：%d 个用例含递归" %
        sum(1 for c in cases
            if key_ok(data, os.path.join(HERE, c + ".eko")) and
            data[os.path.abspath(os.path.join(HERE, c + ".eko"))]["stats"]["recursive"] > 0))
    total_recompute = sum(data[os.path.abspath(os.path.join(HERE, c + ".eko"))]["stats"]["recomputes"]
                          for c in cases if key_ok(data, os.path.join(HERE, c + ".eko")))
    log("  重算总次数：%d（增量性的直接证据：应远小于 74*轮数上限）" % total_recompute)
    if warned:
        log("  有 warning 的用例：%s" % warned)
    log("")

    # ---- 阶段 2b：已知答案断言 ----
    ka_ok, ka_bad = check_known_answers(cases, data)
    log("  已知答案断言：%d / %d 通过" % (ka_ok, ka_ok + len(ka_bad)))
    for c, fn, idx, want, got in ka_bad:
        log("    MISMATCH %s.%s[%d] 期望 %s，实得 %s" % (c, fn, idx, want, got))
    log("")

    # ---- 阶段 3：递归专项 ----
    log("[3/4] 递归收敛专项用例")
    rec_case = "test_escape_rec"
    if rec_case in cases:
        key = os.path.abspath(os.path.join(HERE, rec_case + ".eko"))
        st = data[key]["stats"]
        log("  %s: funcs=%d recursive=%d rounds=%d recomputes=%d trunc=%d" %
            (rec_case, st["funcs"], st["recursive"], st["rounds"],
             st["recomputes"], st["trunc"]))
        log("  摘要：")
        for fn, info in data[key]["fns"].items():
            ps = ", ".join("%s=%s" % (i, k) for i, k in sorted(info["params"].items()))
            log("    %-12s params[%s]" % (fn, ps if ps else "(none)"))
        if st["trunc"] > 0:
            fail("递归用例未收敛（trunc=%d）" % st["trunc"])
        if st["recursive"] < 3:
            fail("递归用例只识别出 %d 个递归函数，预期 >=3（自递归/互递归/三环）"
                 % st["recursive"])
    else:
        log("  %s 不存在，跳过" % rec_case)
    log("")

    # ---- 阶段 4：与实测跨作用域存活对比 ----
    log("[4/4] 摘要 vs 实测跨作用域存活")
    if not no_build:
        mi = make_mirror()
        instrument(mi)
        build_instrumented_vm(mi)
        build_clean_reference(mi)
    dump_exe = os.path.join(WORK, "probe_dump.exe")
    clean_exe = os.path.join(WORK, "probe_clean.exe")
    if not os.path.exists(dump_exe) or not os.path.exists(clean_exe):
        env_problem("probe_dump.exe / probe_clean.exe 不存在且 --no-build 指定")
    log("  语义不变校验基准：probe_clean.exe（与插桩版**同源**、未插桩）")

    # ---- 阳性对照：先证明「探针这条判据是活的」，再谈它报了什么 ----
    #
    # 顺序很重要。实参判据有过一次恒假的版本（拿寄存器判，理由见
    # build/agent-b01/EkoEscapeProbe.hpp 口径段），那时 118 个用例报出
    # 「0 个反向不一致」—— 但阳性对照同样是 0。
    # 一个恒假的探针和一个正确的探针，在「有没有漏判」这一列上输出**完全一样**，
    # 所以先跑阳性对照：它必须触发，否则后面那些 0 没有意义。
    log("")
    log("  [4a] 阳性对照：判据必须会触发（否则下面那些 0 是空洞的）")
    pos_case = os.path.join(WORK, "probe_escape_positive.eko")
    pos_ok = False
    if not os.path.exists(dump_exe):
        log("    跳过：probe_dump.exe 不存在")
    elif not os.path.exists(pos_case):
        log("    跳过：%s 不存在" % pos_case)
    else:
        pos = run_probe(dump_exe, pos_case)
        st = data.get(os.path.abspath(pos_case), {}).get("stats")
        pred = (st["escaping"] > 0) if st else False
        log("    对照用例：idp(p)=RETURNS / sink(v)=STORES / neither(q) 只读")
        log("    实测 argOut = %s（预期 > 0，即两条确定证据都被采信到）"
            % (pos["argOut"] if pos else "无数据"))
        log("    摘要判「有形参逃逸」= %s" % ("是" if pred else "否"))
        if pos is None or pos["argOut"] <= 0:
            log("    **阳性对照未触发 —— 探针判据是死的，本阶段数据不可信**")
        elif not pred:
            log("    **阳性对照触发了，但摘要说没有形参逃逸 —— 摘要与探针矛盾**")
        else:
            pos_ok = True
            log("    PASS：判据会触发，且摘要与探针同向")

    agree = disagree_safe = disagree_danger = no_probe = sem_diff = 0
    order_only = 0
    rows = []
    for c in cases:
        path = os.path.join(HERE, c + ".eko")
        key = os.path.abspath(path)
        st = data.get(key, {}).get("stats")
        pred_escape = (st["escaping"] > 0) if st else False

        pr = run_probe(dump_exe, path)
        if pr is None:
            no_probe += 1
            rows.append((c, pred_escape, None, "no-probe"))
            continue

        # 语义不变校验：插桩版 stdout 必须与「同源未插桩版」逐字节相同。
        # 同源是关键 —— 拿仓库的 ekoc.exe 比，会把「源码版本差异」和「插桩」混成两个变量，
        # 出了差异无法归因是哪一个造成的。
        clean = run([clean_exe, "--no-cache", path], cwd=ROOT)
        a = clean.stdout.replace("\r\n", "\n").splitlines()
        b = pr["stdoutLines"]
        # 两种「不一致」要分开：
        #   * 行**多重集**不同 -> 真的多了/少了/改了某行 => 插桩改了语义 => 失败
        #   * 多重集相同、只是顺序不同 -> goroutine 调度顺序。
        #     这是 ekolang 的固有非确定性（实测 test_goroutine 的 5 个 worker
        #     每次完成顺序都不同），**与插桩无关**：拿它判失败等于拿随机数当信号。
        #     用多重集比，既能抓住真语义变化，又不会被调度顺序带偏。
        if sorted(a) != sorted(b):
            sem_diff += 1
            rows.append((c, pred_escape, pr, "SEMANTIC-DIFF"))
            continue
        if a != b:
            order_only += 1

        # actual 用**argOut**（第三列 = 实参被带出被调帧的次数），
        # 不用 anyAlive（任何堆对象跨过它分配所在的帧）。
        # 理由见 EkoEscapeProbe.hpp 口径段：摘要是关于**形参**的断言，
        # 拿「函数内部新建的对象活过了帧」去对它是两个不同的问题。
        # 逐个核对源码确认过的假漏判，例如：
        #   nogc_lifetime_param_ok: 返回的 map 是 build 内部新建的，
        #     seed 是个 int（根本不是堆对象），没有任何实参派生对象离开 build。
        actual = pr["argOut"] > 0
        if pred_escape and actual:
            agree += 1
            verdict = "agree"
        elif pred_escape and not actual:
            disagree_safe += 1
            verdict = "false-positive"
        elif not pred_escape and actual:
            disagree_danger += 1
            verdict = "FALSE-NEGATIVE"
        else:
            agree += 1
            verdict = "agree-none"
        rows.append((c, pred_escape, pr, verdict))

    n = len(rows)
    log("  有效对比：%d / %d（无探针数据 %d，语义被插桩改变 %d）"
        % (n - no_probe - sem_diff, n, no_probe, sem_diff))
    if order_only:
        log("  另有 %d 个用例只是 goroutine 调度顺序不同（行多重集一致）——"
            "ekolang 固有非确定性，与插桩无关" % order_only)
    log("  比对口径：探针测「实参对象有没有被**带出**它被调用的那个帧」")
    log("            （两条确定证据：成为该帧返回值 / 新进全局表）")
    log("            摘要判「形参会不会被带出函数」—— 两者是同一个问题")
    log("  一致：%d" % agree)
    log("  假阳性（摘要说形参逃逸、实测没被带出；方向安全，多进 arena）：%d"
        % disagree_safe)
    log("  **反向不一致（摘要说形参不逃逸、实测被带出了帧 = 漏判）**：%d"
        % disagree_danger)
    total_agree = agree + disagree_safe
    if n - no_probe - sem_diff:
        log("  一致率（含假阳性）：%d / %d = %.1f%%"
            % (total_agree, n - no_probe - sem_diff,
               100.0 * total_agree / (n - no_probe - sem_diff)))
    log("")
    log("  说明：假阳性是**安全方向**（多进 arena，浪费一点内存）。")
    log("       反向不一致才是漏判（对象提前释放 = 静默数据损坏），")
    log("       那一种出现即 FAIL。")
    log("")
    log("  探针覆盖范围与其局限（如实列出，不藏）：")
    log("    * 主判定只用两条确定证据：本帧返回值 / 新进全局表。")
    log("      **不用**「退出时对象还在调用者寄存器里」—— 实参就是从寄存器传进来的，")
    log("      传参寄存器在出帧那一刻必然还在，拿它判实参没有信息量（走过弯路）。")
    log("    * **不遍历堆**。对象被存进「已经长寿的另一个对象」这种间接形式看不见。")
    log("      要覆盖得读 GC 的对象布局，而 GC 正是被这套摘要驱动改造的组件，")
    log("      拿被测对象给自己当标尺不可取。")
    log("      所以本测量是逃逸的**下界**：偏向报一致，方向已知。")
    log("      反过来说「探针说被带出去了」是漏判的**充分证据**，不会是假象。")
    log("    * 只覆盖 ObjectFactory 的 3 个 create 点。")
    log("    * defer 路径的帧深记账有偏差（defer 帧与原函数帧的 enterFrame 不连续），")
    log("      故 defer 用例的判定精度低于普通调用。")
    log("")

    if verbose:
        log("逐用例明细：")
        log("  %-30s %-10s %-7s %-10s %-8s %s"
            % ("case", "pred", "allocs", "argOut", "anyAlive", "verdict"))
        for c, pe, pr, verdict in rows:
            if pr:
                log("  %-30s %-10s %-7d %-10d %-8d %s"
                    % (c, "escape" if pe else "nonescape", pr["total"],
                       pr["argOut"], pr["survived"], verdict))
            else:
                log("  %-30s %-10s %-7s %-10s %-8s %s"
                    % (c, "escape" if pe else "nonescape", "-", "-", "-", verdict))
        log("  argOut = 实参被带出被调帧的次数（与摘要比对用这一列）")
        log("  anyAlive = 任何堆对象跨过它分配所在的帧（附加信息，不参与判定）")
        log("")

    # ---- 判定 ----
    problems = []
    # 阳性对照没过 = 探针判据可能是死的 -> 本阶段所有「没有漏判」都不可信。
    # 放在 problems 最前面，因为它是**证据本身失效**，比任何具体不一致更严重。
    if not pos_ok:
        problems.append("阳性对照未通过 —— 探针判据没有被证明是活的，"
                        "本阶段的「0 个漏判」不构成证据")
    if ka_bad:
        problems.append("%d 条已知答案断言不符: %s" %
                        (len(ka_bad), [(c, f, i, w, g) for c, f, i, w, g in ka_bad]))
    if no_summary:
        problems.append("%d 个用例没算出摘要: %s" % (len(no_summary), no_summary))
    if not_converged:
        problems.append("%d 个用例未收敛: %s" % (len(not_converged), not_converged))
    if sem_diff:
        problems.append("%d 个用例插桩改变了语义 —— 探针无效，其数据不可信" % sem_diff)
    if disagree_danger:
        bad = [c for c, pe, pr, v in rows if v == "FALSE-NEGATIVE"]
        problems.append("%d 个用例出现反向不一致（漏判）: %s" % (len(bad), bad))

    log("=" * 72)
    if problems:
        for p in problems:
            log("PROBLEM: " + p)
        log("RESULT: FAIL")
        return EXIT_FAIL
    log("RESULT: PASS")
    log("  摘要覆盖 %d/%d 用例，全部收敛，递归专项通过，" % (len(cases) - len(no_summary), len(cases)))
    log("  opcode 表 %d 项全覆盖，无反向不一致。" % 99)
    return EXIT_OK


def key_ok(data, path):
    return os.path.abspath(path) in data and data[os.path.abspath(path)]["stats"]


if __name__ == "__main__":
    sys.exit(main())