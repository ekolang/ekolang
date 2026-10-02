#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Run every test/*.eko that has a .expected sibling, compare exact stdout.

════════════════════════════════════════════════════════════════════════
B04 / 收口清单 E1 —— arena 后端进入默认门禁（2026-10-01 改）
════════════════════════════════════════════════════════════════════════

**改之前这个文件是 E1 的病根。** `run_all_expected.py:98`（旧行号）只传
`--no-cache`，**不传任何 `--gc*`**，于是 `GcOptions.hpp:58` 的默认
`GcStrategy::MarkSweep` 生效：27 个 `nogc_*` 用例的门禁覆盖是
**arena 0/27**。两种后端 stdout 逐字节相同，`.expected` **结构上**区分不了
后端，所以「双模式等价」这个 B04 核心结论此前不在任何门禁里。

现在默认（`python test\run_all_expected.py`，**不设任何环境变量**）对每个用例
跑**两个后端**（`--gc=none` / `--gc=mark-sweep`），各自与同一份 golden 比，
任一不一致就红。另外每次运行都带 `--gc-stats`，把后端判据读出来 ——
**这是「相同」与「arena 压根没跑到」唯一能分开的东西**（见 §模式断言）。

── 为什么选「两个后端都跑」而不是「默认 arena + mark-sweep 当对照」──

两个方案的工作量其实一样（都要跑两次）。选 (b) 的三条理由：

  1. **对称。** (a) 必须回答「哪个后端是规格」，这是个需要外部裁决的问题；
     (b) 不用回答 —— 任一方向的不一致都是失败，没有「默认后端说了不算」
     这块可争地。
  2. **(a) 的「对照格」很容易退化成没人看的第二份报告。** (b) 把它变成
     同一个断言里的两个输入，漏不掉。
  3. **只有 (b) 能逐例挂模式断言。** 断言需要「同一个用例、两个后端、
     两组 stats」才能下结论；(a) 的对照格天然是事后统计，不是断言。

代价（实测，见 doc/b04-E1a-arena-default.md）：VM 侧每例从 1 次进程变 2 次，
全量从约 3s 变约 6s。native 侧**不变**（见 §native 与 --gc 的关系）。

════════════════════════════════════════════════════════════════════════
§ cwd 是**硬约束**，不是习惯
════════════════════════════════════════════════════════════════════════

实测（本轮）：同一个 exe、同一个源文件绝对路径，只改 cwd：

    cwd=ekolang/            → 103/103 通过
    cwd=ekolang/test/       → 103/103 通过
    cwd=ekolang/interpreter/→ 103/103 通过
    cwd=<仓库根>            →  96/103，7 个 ERROR(rc=1)
    cwd=D:\project          → 同上
    cwd=%TEMP%（源文件就在旁边）→ 同上

7 个里有 `test_astar.eko`，报的是

    错误 [241:22]: 无法识别的字符 '+='。检查是否误用了全角标点……

**这条消息是错的**，根因不在标点：`interpreter/compiler/Lexer.hpp:817-823`
的 `Lexer::config()` 用**相对路径**探测关键字表：

    "keywords.json", "../keywords.json", "../../keywords.json",
    "./config/keywords.json", "config/keywords.json"

而 `+=` 这个操作符**只**登记在 `ekolang/keywords.json` 里（`operators` 段
第 12 项），`applyBuiltin()` 不补它。cwd 不在 `ekolang/` 里面就探不到文件，
Lexer 于是拒绝 `+=`，并把原因归给「全角标点」。

`run_gc_matrix.py` 早就写过这条（§3.3 约束 2：「cwd 必须是 ekolang 或
ekolang/test」），本文件此前没有 —— 于是「换个目录跑门禁」会静默掉 7 个用例。
本文件现在 `cwd=ROOT` 写死，并在这里留下原因。**产品层的修法**（把关键字表
从 cwd 相对路径改成编译期内置，或至少让失败消息说「没找到 keywords.json」）
不在本文件权限内，见报告。

════════════════════════════════════════════════════════════════════════
§ 不设 EKO_BIN 也能跑（清单 E5）
════════════════════════════════════════════════════════════════════════

`interpreter\ekoc.exe` 是动态链接的，`interpreter\` 下原本 DLL 数 = 0，
默认调用直接 `0xC0000135`（实测清单 E5）。本轮已把 `build\baseline\` 旁那三个
MinGW DLL 复制到 `interpreter\` 旁，因此默认路径可用。

本文件**不**在运行时偷偷复制 DLL（门禁在跑的时候改仓库是坏习惯）。它做的是
**预检 + 可行动的错误信息**：开跑之前先 `ekoc --version` 一次，rc 命中
`0xC0000135` 就打印「缺哪三个 DLL、从哪复制、为什么」，exit 2。这比让人
从 103 个 `ERROR(rc=1)` 里猜要快得多。

════════════════════════════════════════════════════════════════════════
§ 为什么 native 侧不跟着跑两个后端
════════════════════════════════════════════════════════════════════════

`interpreter/backends/` 下**零处**引用 `gcOptions()` / `GcStrategy`
（本轮 grep 实测），所以 native 代码生成根本不读内存策略；实测两个后端
生成与运行结果一致。唯一会读策略的前置阶段是
`compiler/SemanticAnalyzer.hpp:647-649` 的 `checkNoGcLifetime()`，它**只在
`--gc=none` 下启用**（有 GC 时那类写法完全正确，拦它是误报）。

所以 `--native-gc` 单独给，默认 `mark-sweep`（= 改动前的行为，不改任何人的
既有数字）。想要在 native 上也过一遍 arena-gated 语义检查就显式
`--native-gc none`。**E1 的覆盖结论是 VM 侧的**，这一点不含糊。

════════════════════════════════════════════════════════════════════════
§ native 也跑这份基线（原有设计，保留）
════════════════════════════════════════════════════════════════════════

在这之前 `.expected` 只钉住 VM，后端一致性由 native_diff.py 单独守。
两者**守的不是同一件事**：

  native_diff.py   比 VM 的输出 vs NATIVE 的输出。
                   两端**错得一样**时它放行 —— 而这恰恰是最危险的一类：
                   两端共享同一个误解时，互相印证等于没验证。
  .expected        是人工审过的黄金文件，**不依赖任何一端的实现**。
                   两端一起错，它照样抓。

实测（本机 g++ 16.2.0 MinGW-w64，4 个 session 并发时的偏乐观值）：
    VM     0.03s/例   103 例全量约   3s（两个后端约 6s）
    NATIVE 3.43s/例   103 例全量约 353s（耗时几乎全是 g++ 编译）

为什么 8s 的超时对 native 不够：光编译就 3.4s，慢盘/并发下会顶到 10s+。
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))
# EKO_BIN 可覆盖编译器路径（主 exe 被别人的差分占用时换一个二进制用）
EKO = os.environ.get("EKO_BIN") or os.path.join(ROOT, "interpreter", "ekoc.exe")

# VM 跑得很快，超时卡的是「挂死」；native 的耗时几乎全在 g++ 上，
# 必须宽松，否则会把「编译慢」误报成「程序挂死」。
TIMEOUT_VM = 8
TIMEOUT_NATIVE = 90

# rc == 0xFFFFFFFF：Windows 上「子进程根本没被启动起来」的标准返回值。
# 实测在 4 个 session 并发编译时撞到过（test_unit02_arith_sub.eko）。
# 不重试的后果是它伪装成语义失败，而且纯属运气 —— 失败集合每轮都不一样。
# native_diff.py 里有同一套处理（_run_with_retry），这里保持一致。
LAUNCH_FAILED = 4294967295

# rc == 0xC0000135：STATUS_DLL_NOT_FOUND。**实测**（把 ekoc.exe 单独复制到
# 一个没有 DLL 的目录、PATH 只留 C:\Windows\system32;C:\Windows 跑
# `ekoc --version`）触发。
#
# ⚠️ **同一个故障在两个宿主里是两种数**（本轮实测，两者都打过）：
#
#     PowerShell  $LASTEXITCODE = -1073741515   （有符号）
#     Python      returncode    = 3221225781    （无符号，等于 2^32-1073741515）
#
# 只写其中一种 → 判据在另一个宿主里永远不成立，于是预检静默失效。
# 这正是「断言没被证明能红」的典型形态，所以两个都收。
#
# 它与 LAUNCH_FAILED 是两件事：那个重试一次就好，这个重试一万次也不会好
# —— DLL 不在搜索路径里。所以不重试，直接给可行动的错误信息。
DLL_NOT_FOUND = frozenset((-1073741515, 3221225781))

# 缺 DLL 时要哪三个文件，以及从哪拿。清单 E5 实测 interpreter\ 下 DLL 数 = 0。
MINGW_DLLS = ("libstdc++-6.dll", "libgcc_s_seh-1.dll", "libwinpthread-1.dll")
DLL_SOURCE_DIR = os.path.join(ROOT, "build", "baseline")

# ── --gc-stats 的统计块 ─────────────────────────────────────────────────
#
# **实测打在 stdout，不是 stderr**（`interpreter/Interpreter.hpp:960-964` 用的是
# std::cout，且在程序正文之后追加）。后果：一旦给某次运行加 `--gc-stats`，
# stdout 就不再与 golden 逐字节相同。所以每次运行都带它，然后**从尾部**把
# 整块摘掉再比 golden —— 一次进程调用同时拿到「可比对的 stdout」和「后端判据」，
# 不需要为了 stats 再跑一遍（那会把进程数翻到 4 次/例）。
#
# 用**从尾部锚定的整块正则**而不是「find(marker) 之后全切」：后者遇到程序自己
# 打印过 `=== GC Stats ===` 就会把真输出截掉，而且是静默的。
STATS_BLOCK_RE = re.compile(
    r"=== GC Stats ===\r?\n"
    r"[ \t]*bytes_allocated:[ \t]*(\d+)[ \t]*\r?\n"
    r"[ \t]*bytes_freed:[ \t]*(\d+)[ \t]*\r?\n"
    r"[ \t]*objects_alive:[ \t]*(\d+)[ \t]*\r?\n"
    r"[ \t]*collections:[ \t]*(\d+)[ \t]*(?:\r?\n)?\Z")

# `=== GC Stats: 不可用（VM 未暴露 GC） ===` —— VM 没暴露 GC 时的形态。
# 出现它等于「后端判据拿不到」，必须报出来而不是当成 0。
STATS_UNAVAILABLE = "=== GC Stats: 不可用"


def norm(s):
    return s.replace("\r\n", "\n").replace("\r", "\n")


def split_stats(stdout_text):
    """把尾部统计块摘掉。返回 (程序 stdout, stats dict 或 None, 诊断串)。

    stats 的四个键与 run_gc_matrix.py:141 `parse_mode_assertion()` 同名同源，
    免得两处解析出两套口径。
    """
    t = stdout_text or ""
    m = STATS_BLOCK_RE.search(t)
    if m:
        return (t[:m.start()],
                {"bytes_allocated": int(m.group(1)),
                 "bytes_freed": int(m.group(2)),
                 "objects_alive": int(m.group(3)),
                 "collections": int(m.group(4))},
                "")
    if STATS_UNAVAILABLE in t:
        return t, None, "stats 块是「不可用」形态：VM 没暴露 GC，拿不到后端判据"
    if "=== GC Stats ===" in t:
        return t, None, "stdout 里有统计块但形状不匹配，后端判据不可信"
    return t, None, "stdout 里没有统计块（--gc-stats 没生效？）"


# 源文件里带这个标记的用例按「内容集合」比，不校验行序。
# `go` 起的协程是真并发，打印顺序天生不确定（test_goroutine.eko 连跑 5 次
# 能拿到 5 种排列）。要求逐行一致等于要求「并发 = 确定性」，那是假的。
# 少了任何一行、或多出一行，排序后仍然会被抓出来。
# 标记是注释，不影响语义。
UNORDERED_MARKERS = ("diff: unordered", "输出顺序无关")


def is_unordered(eko_path):
    try:
        src = open(eko_path, encoding="utf-8", errors="replace").read()
    except OSError:
        return False
    return any(m in src for m in UNORDERED_MARKERS)


# native 侧失败的三种**性质完全不同**的类别，混在一起报会让人误判：
#   PARSE-GAP   native parser 不认这个语法（chan / struct 声明 …）。
#               是「功能没做」，不是「做错了」，归属在前端缺口。
#   COMPILE-FAIL ekoc 生成的 C++ 编译不过（g++ 报错）。是代码生成的缺陷。
#   NOGC-REJECT 语义分析在 --gc=none 下把这个程序判死了
#               （SemanticAnalyzer.hpp:647 checkNoGcLifetime）。**这一类
#               本轮新增**：它在 mark-sweep 下必然是绿的，所以它只在双后端
#               门禁下才看得见 —— 「arena 比 GC 更严」这件事第一次被门禁记下来。
#   MISMATCH    程序跑起来了、也正常退出了，但输出与黄金不符。
#               语义层面的不一致 —— 最需要人判断的一类。
# VM 侧只有 MISMATCH 值得细看：VM 挂了通常意味着基线或 VM 有问题。
def classify(rc, stderr, got):
    if rc == 0:
        return "MISMATCH"
    tail = stderr.lower()
    if "Semantic Error" in stderr:
        return "NOGC-REJECT"
    if "语法错误" in stderr or "syntax error" in tail or "unexpected" in tail:
        return "PARSE-GAP"
    if "编译失败" in stderr or "error:" in tail:
        return "COMPILE-FAIL"
    return "ERROR(rc=%s)" % rc


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def preflight():
    """开跑之前确认 exe 真的能起来。返回 True 可以继续。

    **为什么要有这一步（清单 E5）**：`interpreter\\ekoc.exe` 是动态链接的。
    DLL 缺失时 Windows 直接拒绝启动，Python 看到的是 rc=0xC0000135，
    103 个用例会全部变成同一个 `ERROR(rc=-1073741515)` —— 从输出里根本
    猜不出根因。这里用一个真实的 `ekoc --version` 进程（1 次，约 50ms）
    把它变成一句能照着做的提示。
    """
    if not os.path.exists(EKO):
        print("ERROR: ekoc.exe not found: %s" % EKO, file=sys.stderr)
        print("       设 $env:EKO_BIN 指向一个可用的 exe，或看 "
              "doc/b04-E1a-arena-default.md §DLL", file=sys.stderr)
        return False
    try:
        r = subprocess.run([EKO, "--version"], capture_output=True, text=True,
                           encoding="utf-8", errors="replace", timeout=30, cwd=ROOT)
    except OSError as e:
        print("ERROR: 无法执行 %s: %s" % (EKO, e), file=sys.stderr)
        return False
    except subprocess.TimeoutExpired:
        print("ERROR: %s --version 30s 内没退出（这个 exe 不对？）" % EKO, file=sys.stderr)
        return False
    if r.returncode in DLL_NOT_FOUND:
        print("", file=sys.stderr)
        print("=" * 72, file=sys.stderr)
        print("EKO 启动失败 0xC0000135 = STATUS_DLL_NOT_FOUND（缺 MinGW 运行时）", file=sys.stderr)
        print("  exe : %s" % EKO, file=sys.stderr)
        print("  缺  : %s" % ", ".join(MINGW_DLLS), file=sys.stderr)
        print("  原因: exe 是动态链接的，Windows 找不到上面三个 DLL 就拒绝启动，", file=sys.stderr)
        print("        不会跑起来再报错。所以 103 个用例会一起变成同一个 rc。", file=sys.stderr)
        print("  解法: 把三个 DLL 复制到 exe 旁边（一次就够）", file=sys.stderr)
        print("        Copy-Item '%s\\%s' '%s' -Force"
              % (DLL_SOURCE_DIR, "*.dll'", os.path.dirname(EKO)), file=sys.stderr)
        print("  或者: $env:EKO_BIN 指向一个自带 DLL 的副本", file=sys.stderr)
        print("=" * 72, file=sys.stderr)
        return False
    return True


def preflight_native():
    """只在要跑 native 时检查 g++ 在不在 PATH 上。

    **为什么要有这一步**：native 编译是由 ekoc 调起 `g++` 完成的，而「找不到
    g++」这件事 ekoc 自己报成 **「C++ 编译失败 (rc=1)」**（实测，见 §P0-D）。
    门禁的 classify() 看到「编译失败」就归成 `COMPILE-FAIL`，注释里写着
    「是代码生成的缺陷」—— 于是一个**环境问题**被报成 103 个代码生成缺陷。
    这跟 P0-A 是同一类毛病：报错指向了一个完全无关的方向。

    与 DLL 预检一样，开跑前用一次真实进程把它变成能照着做的提示，exit 2。
    """
    exe = shutil.which("g++") or shutil.which("g++.exe")
    if exe:
        return True
    print("", file=sys.stderr)
    print("=" * 72, file=sys.stderr)
    print("g++ 不在 PATH 上，native 编译一定失败（清单 E5 同类问题）", file=sys.stderr)
    print("  实测: 缺 g++ 时 ekoc 报的是「C++ 编译失败 (rc=1)」，不是「找不到编译器」，", file=sys.stderr)
    print("        门禁因此把 103 个用例全判成 COMPILE-FAIL（= 代码生成缺陷），方向完全错了。", file=sys.stderr)
    print("  解法: 把 MinGW 的 g++ 目录加进 PATH（本机是 C:\\Environment\\cpp\\mingw64\\bin）,", file=sys.stderr)
    print("        或者只跑 VM 侧（默认 --target vm，本来就不需要 g++）:", file=sys.stderr)
    print("        python test\\run_all_expected.py --target vm", file=sys.stderr)
    print("=" * 72, file=sys.stderr)
    return False


def run_one(path, artifacts, native, gc_mode):
    """跑一个用例，返回 (rc, stdout, stderr)；rc 为字符串 'TIMEOUT' 表示超时。

    LAUNCH_FAILED 时重试一次：那个返回值只说明「进程没起来」，与程序对错无关。
    DLL_NOT_FOUND 不重试（preflight 已经拦过；这里再遇到就是中途 DLL 被抽走了），
    直接原样返回，让上层归到 ERROR 类并把 rc 打出来。
    """
    args = [EKO]
    if native:
        args += ["--target=native", "--artifacts", artifacts]
    if gc_mode:
        args.append("--gc=" + gc_mode)
        # 统计块走 stdout，所以**每次**都带，事后从尾部摘掉。省掉它就得
        # 为后端判据再跑一遍，进程数直接翻倍。
        args.append("--gc-stats")
    args += ["--no-cache", path]
    timeout = TIMEOUT_NATIVE if native else TIMEOUT_VM
    label = "%s%s %s" % ("NATIVE" if native else "VM",
                         "/" + gc_mode if gc_mode else "",
                         os.path.basename(path))
    last = ("TIMEOUT", "<hung>", "")
    for attempt in (1, 2):
        try:
            r = subprocess.run(args, capture_output=True, text=True, encoding="utf-8",
                               errors="replace", timeout=timeout, cwd=ROOT)
        except subprocess.TimeoutExpired:
            return "TIMEOUT", "<hung>", ""
        if r.returncode != LAUNCH_FAILED:
            return r.returncode, r.stdout, r.stderr
        last = (r.returncode, r.stdout, r.stderr)
        if attempt == 1:
            # 重试过的事实必须打到 stderr：它不该被当成「通过」悄悄吞掉，
            # 但也不该混进 stdout —— 基线比的就是 stdout。
            print("  [retry] %s: 首次 rc=%d（子进程未能启动），重试"
                  % (label, LAUNCH_FAILED), file=sys.stderr)
            time.sleep(1.0)
    return last


def compare(exp, got, unordered):
    if unordered:
        return "\n".join(sorted(exp.split("\n"))), "\n".join(sorted(got.split("\n")))
    return exp, got


def show_diff(tag, exp, got):
    e, g = exp.splitlines(), got.splitlines()
    for i in range(max(len(e), len(g))):
        a = e[i] if i < len(e) else "<missing>"
        b = g[i] if i < len(g) else "<missing>"
        if a != b:
            print("    %s line %d: expected=%r  got=%r" % (tag, i + 1, a, b))


def mode_verdict(a_stats, m_stats):
    """给「这个用例的 arena 到底跑没跑」下一个诚实的结论。

    **单看一遍的 stats 是分不出来的。** 分配量小的程序在 mark-sweep 下也
    可能 `collections=0`（压根没触发回收），arena 下同样 `collections=0`
    —— 两者逐字节相同。所以判据必须是**两遍的差分**：

        两边 stats 不同  ⇒ arena 确实被实例化了（这是硬证据）
        两边 stats 相同  ⇒ **不可判定**

    「不可判定」不是失败也不是通过，是「这条用例在结构上无法证明后端」。
    报告里必须原样打出来，不许折算进绿灯 —— 折算就是把「没证明」写成
    「证明了」，那正是 E1 说的「相同既可能是等价成立也可能是压根没跑到」。
    """
    if a_stats is None or m_stats is None:
        return "no-stats", "拿不到 stats"
    if a_stats != m_stats:
        return "differential", "两后端 stats 不同 ⇒ arena 确实跑过"
    return "inconclusive", "两后端 stats 逐字段相同 ⇒ 无法区分（分配量太小没触发回收）"


def main():
    ap = argparse.ArgumentParser(
        description="对有 .expected 的用例跑回归。默认 VM + **两个 GC 后端**"
                    "（arena / mark-sweep），任一不一致就红。")
    ap.add_argument("--target", choices=("vm", "native", "both"), default="vm",
                    help="跑哪个后端（编译目标）。both = VM 与 native 都对同一份"
                         "黄金文件负责（推荐，但每例多一次 g++）")
    ap.add_argument("--gc", choices=("both", "none", "mark-sweep"), default="both",
                    help="VM 侧的内存策略覆盖。both = 每个用例在 arena 与 "
                         "mark-sweep 各跑一遍（默认，收口清单 E1）。"
                         "none / mark-sweep = 只跑一个后端（排查用）")
    ap.add_argument("--native-gc", choices=("none", "mark-sweep", "both"),
                    default="mark-sweep",
                    help="native 侧的 --gc 覆盖。默认 mark-sweep = 改动前的行为。"
                         "native 代码生成不读 GcStrategy（backends/ 下零引用），"
                         "唯一会读的是 SemanticAnalyzer 的 arena-gated 生命周期检查")
    ap.add_argument("--only", help="只跑文件名含该子串的用例（排查用）")
    ap.add_argument("--list-classes", action="store_true",
                    help="按失败类别列出用例，不打印逐行差异")
    ap.add_argument("--gc-report", action="store_true",
                    help="打印逐例的 arena / mark-sweep stats 与后端判据（默认就会"
                         "打印摘要；这个开关打全表）")
    args = ap.parse_args()

    # ── 每个 exit 2 都必须说清**自己**为什么 ──────────────────────────
    #
    # 为什么加这两行（2026-10-02 实测）：`return 2` 有三个成因
    #   :422 preflight 失败      —— ekoc 不可用        = 被测产物坏了
    #   :424 preflight_native 失败 —— g++ 不在 PATH     = **本机环境**
    #   :626 跑前跑后 sha256 不同  —— 有人换了 exe       = 数字描述了不存在的组合
    # 而上游 ci_check.py:803 把 exit 2 **无条件**写成「找不到 ekoc」。
    # 于是一条纯环境问题被报成 P0，而 P0 的定义是「被测对象坏了」
    # （ci_check 自己 :736-737 就是这么定义的）—— 归因错会让下一个人去查
    # 错的地方（仓库产物），而真正该修的是这台机器的 PATH。
    #
    # 之前只能靠正则匹配人类可读 stderr，那正是上面那条误归因的来源
    #（而且截断到 300 字符时，恰好把唯一那条出路 `--target vm` 砍掉了）。
    # 这里给出**机器可读**的成因码：它是事实陈述，不是判定。
    if not preflight():
        sys.stderr.write("EKOGATE_REASON=ekoc-unusable\n")
        sys.stderr.flush()
        return 2
    if args.target in ("native", "both") and not preflight_native():
        sys.stderr.write("EKOGATE_REASON=toolchain-missing\n")
        sys.stderr.flush()
        return 2

    # 跑前锚定 exe 的 sha256。清单 §8.2：只读线的结论必须锚定它测的那个
    # 版本；这里更狠一点 —— 门禁自己也要锚定，因为并发线会换 interpreter/ekoc.exe
    # （run_gc_matrix.py §3.3 约束 3 记录过本批期间 sha 变过一轮）。
    sha_before = sha256_file(EKO)
    print("ekoc : %s" % EKO)
    print("sha256 跑前 = %s" % sha_before)
    print("cwd   = %s   (硬约束：见本文件头部 §cwd)" % ROOT)
    print("gc    = %s   target = %s   native-gc = %s"
          % (args.gc, args.target, args.native_gc))

    names = sorted(f for f in os.listdir(HERE)
                   if f.endswith(".eko") and os.path.exists(os.path.join(HERE, f[:-4] + ".expected")))
    if args.only:
        names = [n for n in names if args.only in n]
    if not names:
        print("没有匹配的用例")
        return 0

    # native 的产物交给本脚本自己管：用 --artifacts 指定一个临时目录，
    # ekoc 一个字都不会删（目录归调用方），所以清理责任在我们这里。
    # 这也正是 --artifacts 存在的意义 —— 显式落点，不去猜临时目录叫什么。
    artifacts = tempfile.mkdtemp(prefix="eko-expected-") if args.target in ("native", "both") else None

    # 要跑哪些「(编译目标, gc 后端)」组合。用例个数与组合数都不写死，
    # 每次从 test/ 目录扫描（清单 §7：门禁数字是移动靶）。
    vm_modes = ["none", "mark-sweep"] if args.gc == "both" else [args.gc]
    native_modes = (["none", "mark-sweep"] if args.native_gc == "both"
                    else [args.native_gc])
    targets = ["vm", "native"] if args.target == "both" else [args.target]
    lanes = [(t, m) for t in targets
             for m in (vm_modes if t == "vm" else native_modes)]

    # key = (用例, lane) -> (状态, rc, exp, got, err, stats, stats_note)
    #   状态 ∈ OK / MISMATCH / PARSE-GAP / COMPILE-FAIL / NOGC-REJECT / ERROR / TIMEOUT
    result = {}
    try:
        for name in names:
            path = os.path.join(HERE, name)
            exp_raw = norm(open(os.path.join(HERE, name[:-4] + ".expected"),
                                encoding="utf-8", errors="replace").read())
            unordered = is_unordered(path)
            for t, m in lanes:
                native = (t == "native")
                rc, out, err = run_one(path, artifacts, native, m)
                body, stats, note = split_stats(out)
                got = norm(body)
                exp_cmp, got_cmp = compare(exp_raw, got, unordered)
                if rc == 0 and got_cmp == exp_cmp:
                    result[(name, t, m)] = ("OK", 0, exp_cmp, got_cmp, "", stats, note)
                elif rc == "TIMEOUT":
                    result[(name, t, m)] = ("TIMEOUT", rc, exp_cmp, got_cmp, "", stats, note)
                else:
                    result[(name, t, m)] = (classify(rc, err, got_cmp), rc, exp_cmp,
                                            got_cmp, err, stats, note)
    finally:
        # 编译失败时 ekoc 刻意保留 .gen.cpp 供定位；这里只管本进程自己建的目录
        if artifacts and os.path.isdir(artifacts):
            shutil.rmtree(artifacts, ignore_errors=True)

    # ── 后端一致性：arena 与 mark-sweep 的 stdout 必须一致 ────────────────
    #
    # 这一条是 E1 真正新增的断言。以前没有任何门禁检查它 —— 而两种后端
    # stdout 相同恰恰是「等价成立」与「arena 没跑到」无法区分的根源。
    divergence = []
    if args.gc == "both" and args.target in ("vm", "both"):
        for name in names:
            a = result[(name, "vm", "none")]
            b = result[(name, "vm", "mark-sweep")]
            if a[0] in ("OK", "MISMATCH") and b[0] in ("OK", "MISMATCH") \
                    and a[3] != b[3]:
                divergence.append(name)

    # ── 逐用例输出 ──
    for name in names:
        bad = [(t, m, result[(name, t, m)]) for t, m in lanes
               if result[(name, t, m)][0] != "OK"]
        if not bad and name not in divergence:
            continue
        cells = " ".join("%s/%s=%s" % (t, m, result[(name, t, m)][0]) for t, m in lanes)
        if args.list_classes:
            print("[FAIL] %-28s %s" % (name, cells))
            continue
        print("[FAIL] %-28s %s" % (name, cells))
        if name in divergence:
            print("    GC-DIVERGENCE: arena 与 mark-sweep 的 stdout 不一致 ——")
            print("      同一份源码、同一份语义，只换内存后端就得到不同结果。")
            print("      这一条在任何单后端门禁下都是隐形的。")
        for t, m, rec in bad:
            st, rc, exp_cmp, got_cmp, err, _stats, note = rec
            tag = (t[:2].upper() + "/" + m).upper()
            if st == "TIMEOUT":
                print("    %s: 程序挂死（%ds 内没退出）"
                      % (tag, TIMEOUT_NATIVE if t == "native" else TIMEOUT_VM))
                continue
            print("    %s: %s (exit=%s)" % (tag, st, rc))
            if st == "MISMATCH":
                show_diff(tag, exp_cmp, got_cmp)
            if note:
                print("    %s stats: %s" % (tag, note))
            if err.strip():
                print("    %s stderr: %s" % (tag, err.strip().splitlines()[0][:160]))

    # ── 后端判据：arena 到底有没有真的跑 ─────────────────────────────────
    #
    # 清单 E1 的原话：「相同」既可能是「等价成立」也可能是「arena 压根没跑到」，
    # 单看 stdout 永远分不开，必须看 stats。所以这一节**默认就打**，不是可选的。
    proof = {"differential": [], "inconclusive": [], "no-stats": []}
    rows = []
    for name in names:
        a_stats = result[(name, "vm", "none")][5] if ("vm", "none") in \
            [(t, m) for t, m in lanes] else None
        m_stats = result[(name, "vm", "mark-sweep")][5] if ("vm", "mark-sweep") in \
            [(t, m) for t, m in lanes] else None
        if args.gc != "both":
            verdict, why = "skipped", "--gc=%s：只跑一个后端，差分判据用不了" % args.gc
        else:
            verdict, why = mode_verdict(a_stats, m_stats)
        proof.setdefault(verdict, []).append(name)
        rows.append((name, a_stats, m_stats, verdict, why))

    if args.gc == "both" and args.target in ("vm", "both"):
        print()
        print("── 后端判据（arena 是不是真的跑了）─────────────────────────────")
        print("  硬证据 differential  %3d   两后端 stats 不同 ⇒ arena 确实被实例化"
              % len(proof["differential"]))
        print("  不可判定 inconclusive %3d   两后端 stats 逐字段相同 ⇒ 结构上区分不了"
              % len(proof["inconclusive"]))
        print("  无判据   no-stats     %3d   stats 块没拿到" % len(proof["no-stats"]))
        if proof["inconclusive"]:
            print("  不可判定的用例（**不是通过**，是「无法证明」）：")
            for n in proof["inconclusive"]:
                a = result[(n, "vm", "none")][5] or {}
                print("    %-34s 两边都是 collections=%s objects_alive=%s"
                      % (n, a.get("collections"), a.get("objects_alive")))
            print("    原因：这些程序分配量太小，mark-sweep 从不触发回收，于是")
            print("          「arena 的累计分配量」与「GC 的存活峰值」完全相等，")
            print("          差分为零宽。唯一可分辨的第二个判据是 --max-heap")
            print("          （arena 查累计、GC 查存活），见报告 §逐例证明。")
        if proof["no-stats"]:
            print("  拿不到 stats 的用例：%s" % ", ".join(proof["no-stats"]))

    if args.gc_report or True:
        # 全表默认就打：这是「覆盖彻底」的凭据，藏起来等于没做。
        print()
        print("── 逐例 stats ──────────────────────────────────────────────────")
        print("  %-34s %-28s %-28s %s" % ("case", "arena(--gc=none)", "mark-sweep", "判据"))
        for name, a, m, verdict, _why in rows:
            def f(s):
                if not s:
                    return "-"
                return "coll=%s alive=%s freed=%s" % (s["collections"], s["objects_alive"],
                                                      s["bytes_freed"])
            print("  %-34s %-28s %-28s %s" % (name, f(a), f(m), verdict))

    # ── 汇总 ──
    print()
    if args.target == "both" or len(lanes) > 1:
        buckets = {"both-ok": [], "vm-only": [], "vm-bad": [], "both-bad": []}
        for name in names:
            sts = [result[(name, t, m)][0] for t, m in lanes]
            if all(s == "OK" for s in sts) and name not in divergence:
                buckets["both-ok"].append(name)
            elif sts.count("OK") == len(sts) - 1 and sts[0] == "OK":
                buckets["vm-only"].append(name)      # <- 其它 lane 的问题
            elif sts[-1] == "OK":
                buckets["vm-bad"].append(name)       # <- 前面 lane 的问题，或基线过期
            else:
                buckets["both-bad"].append(name)     # <- 最需要人判断
        for k in ("both-ok", "vm-only", "vm-bad", "both-bad"):
            print("  %-9s %3d" % (k, len(buckets[k])))
        print()
        for k in ("vm-only", "vm-bad", "both-bad"):
            if buckets[k] and not args.list_classes:
                print("  %s:" % k)
                for n in buckets[k]:
                    print("    %-28s %s" % (n, " ".join(
                        "%s/%s=%s" % (t, m, result[(n, t, m)][0]) for t, m in lanes)))
                print()
        total_bad = sum(len(buckets[k]) for k in ("vm-only", "vm-bad", "both-bad"))
        total_bad += len([n for n in divergence if n in buckets["both-ok"]])
        tag = "%s/%s" % (args.target, args.gc)
        print("==== %d cases: %d passed / %d failed (%s) ===="
              % (len(names), len(buckets["both-ok"]), total_bad, tag))
        rc_out = 1 if total_bad else 0
    else:
        t, m = lanes[0]
        passed = sum(1 for n in names if result[(n, t, m)][0] == "OK")
        failed = len(names) - passed
        print("==== %d cases: %d passed / %d failed (%s/%s gc=%s) ===="
              % (len(names), passed, failed, t, m, args.gc))
        rc_out = 1 if failed else 0

    # 跑后再锚一次。**不一致 = 整轮结论作废**：中途有人换了 exe，
    # 那么「103/103 通过」这句话描述的是一个不存在的二进制组合。
    # 这不是「告警」级别，是 exit 2 —— 与 run_gc_matrix.py:446-451 同一处理。
    sha_after = sha256_file(EKO)
    if sha_after != sha_before:
        print()
        print("P0: ekoc.exe 在本轮期间被替换（跑前 %s / 跑后 %s），整轮结论作废"
              % (sha_before[:16], sha_after[:16]))
        sys.stderr.write("EKOGATE_REASON=ekoc-replaced\n")
        sys.stderr.flush()
        return 2
    print("     ekoc.exe sha256 跑后 = %s（与跑前一致，本轮结论有效）" % sha_after)
    return rc_out


if __name__ == "__main__":
    sys.exit(main())
