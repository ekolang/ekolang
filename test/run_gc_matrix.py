#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""双模式门禁运行器 —— 见 doc/b04-test-rebuild-plan.md §3.3 / §4.1

本版接上了 **全部 4 格**（B4.0.3 骨架阶段只跑 A/C），并接上了受控 OOM 的断言机制。
对应收口清单-20261001 的 **E1 / E5 / E14**。

── 这个文件为什么存在 ────────────────────────────────────────────────

`doc/b04-test-rebuild-plan.md` §3 的问题是: 全部门禁用例一个都不声明 GC,
而新默认路径下它们该怎么处理？§3.1 给出的方案是给每个文件加一行
`import "gc";`（76 个文件共 988 字节）。§3.3 给出的更好的方案是
**一个字节都不改语料**：

    把 test/<name>.eko 复制到临时工作区 → 在**副本**末尾追加 `import "gc";`
    → 用固定的 ekoc.exe 副本、cwd=ekolang 跑副本 → stdout 与**原 .expected**
      逐字节比对。

收益（§3.3 原文）：
  - 语料零改动 → 那 988 字节也不存在了，`git diff` 里永远看不到 `test/*.eko`；
  - 不需要动任何 `.expected`；
  - 同一份语料天然可跑两种模式：「带 import 的副本」= GC 模式，
    「原文件」= 默认路径 —— 这是 §4 双模式交叉门禁的免费副产品。

── 为什么不动 run_all_expected.py ────────────────────────────────────

它是全仓共享的 runner，多条并发线同时依赖它；本批的硬约束明确禁止修改它。
因此本文件**新增**而不改动它，代价是 `norm` / `is_unordered` / LAUNCH_FAILED
重试这几段逻辑各写了一份（不能 import：run_all_expected.py 结尾直接
`sys.exit(main())`，import 它的瞬间就会把调用方的进程一起退掉）。
等 B4.5 独占窗口再抽公共模块。

── §3.3 实测出来的三条硬约束（不写下来一定踩）──────────────────────

  1. 临时工作区需要 `lib/` 邻居。
     `math.eko` 在 `test/lib/math.eko`，不是 `test/math.eko`。只复制 .eko 的
     第一版让 `test_import` / `test_native_gaps` 报 `无法找到模块: math.eko`。
  2. cwd 必须是 `ekolang` 或 `ekolang/test`。
     同一文件、同一 exe，cwd=`litematica-preview` 时 7 个用 `+=` 的用例假失败，
     cwd=`ekolang` 时全过 —— 模块搜索路径与源码所在目录无关，只看 cwd。
     本脚本显式 `cwd=ROOT`，不依赖调用者的 cwd。
  3. 必须固定 ekoc.exe 副本。
     并发 session 换 `interpreter/ekoc.exe`（实测本批期间 sha 变过一轮）
     会让整轮结论作废。本脚本跑前跑后各算一次 sha256，不一致直接 exit 2。

── 一个实测更正：`--gc-stats` 打在 **stdout**，不是 stderr ──────────

§4.2 写的是「必须由运行器解析 stderr 后判定」。本轮实测：`--gc-stats` 的
`=== GC Stats ===` 整块出现在 **stdout**，`stderr` 是空字符串。
后果是任何需要读统计块的运行**都必须单独再跑一次** —— 与 golden 比对的那一次
绝不能带它，否则统计块混进 stdout，失败看起来像「程序输出变了」，极具误导性。
见 `strip_stats()` / `run_one()`。

═══════════════════════════════════════════════════════════════════
E1: 4 格全开 —— 每格的模式断言是**两层**的，缺一层就等于没断言
═══════════════════════════════════════════════════════════════════

骨架阶段只跑 A/C，B/D 两格（唯一传 `--gc=none` 的两格）没接。B4 验收的核心
结论「双模式等价」此前**在门禁里一次都没被执行过**，arena 后端覆盖率 0/27。

单层断言是不够的，这一步踩过坑：

  **只有「每例断言」这一层 ⇒ 门禁可能整格通过却什么都没证明。**
  因为小程序的 `--gc-stats` 在两种后端下**逐字节相同**
  （实测 collections: 0 / objects_alive: 4，两边一样）—— 分配量不够，
  根本没触发回收，判据恒为真。所以在 D 格对每个用例断言 `collections==0`
  本身是**空的**：mark-sweep 下没触发回收时也是 0。

  ⇒ 所以每格跑之前先用 `nogc_mode_oracle.eko`（分配量已知的专用探针）跑一次
     **本格的模式判据**，只有探针给出了区分度，本格那些弱判据才有意义。
     探针无区分度 ⇒ 直接 exit 2，不报绿。这一层是**本格成立的前提**。

各格的判据（全部是实测出来的阈值，不是推导）：

  格  declared  --gc=          实际后端   弱判据（每例）
  A   是        mark-sweep     GC          —
  B   是        none           GC(覆盖)   stats == A 格同例的 stats
  C   否        mark-sweep     GC          —
  D   否        none           arena       collections == 0 且 bytes_freed == 0

B 格的判据是**相等性**而不是某个固定数字：`--gc=none` 真的被 `import "gc"`
盖住了的话，B 与 A 的统计块会逐项不同（大用例上 objects_alive 差一个数量级）。
相等性在所有用例上都成立，比「collections>0」在小用例上无意义要强。

探针判据（`nogc_mode_oracle.eko`，分配量固定 30000 轮）：

  mark-sweep 格   collections >= 1 且 bytes_freed >= 1
  --gc=none 格    collections == 0 且 bytes_freed == 0 且 objects_alive >= 10000

实测四格的值（2026-10-01，基线 exe 1992e8cc…0fcf79）：

  A declared + mark-sweep  collections=11 objects_alive=1756  bytes_freed=11525184
  B declared + none        collections=11 objects_alive=1756  bytes_freed=11525184
  C 不声明 + mark-sweep    collections=11 objects_alive=1756  bytes_freed=11525184
  D 不声明 + none          collections=0  objects_alive=30004 bytes_freed=0

第一行就是 §4.1 的 B 格: 命令行**不能**覆盖程序里的 `import "gc"`。

═══════════════════════════════════════════════════════════════════
E5: 默认 exe 路径 → 自己探测，并且**探测方式是把它跑起来**
═══════════════════════════════════════════════════════════════════

骨架阶段 `EKO = EKO_BIN or interpreter/ekoc.exe`，而 `interpreter/` 下
**DLL 数 = 0**，exe 又是动态链接的 —— 于是不设 `EKO_BIN` 时每个用例都拿到
`0xC0000135`，门禁整片假红（实测 0 passed / 103 failed），而设了
`EKO_BIN` 才是 103/103。一个 100% 假红的门禁比没有门禁更糟：它会让人
以为脚本坏了，或者更糟 —— 让人习惯性地忽略它。

**「文件存在」不是「能跑」。** 所以探测不查文件是否存在，而是真的执行一次
`--version` 并要求 rc==0 且 stdout 以 `ekoc ` 开头。DLL 缺失时 Windows 返回
`0xC0000135`（3221225781），这个 rc 会被单独识别成「缺 DLL，不是程序问题」，
并给出可以照抄的三条修法。所有候选都失败时报**全部**候选的失败原因，不是
一句「not found」。

候选顺序（第一个能跑的就是它）：
  1. `$EKO_BIN`（或 `--eko`）—— 显式指定**不做回退**：指定了就必须能用，
     否则报它自己的失败原因。静默换一个 exe 等于换一个被测物。
  2. `build/baseline/ekoc.exe` —— 钉住的快照，旁边就有那三个 DLL。
     排在 `interpreter/` 之前是刻意的：本文件的 §3.3 约束 3 要求门禁用固定
     副本，而 `interpreter/ekoc.exe` 是别的线随时会换的位置。
  3. `interpreter/ekoc.exe`
  4. `build/*/ekoc.exe`（目录扫描，不写死具体子目录名）

═══════════════════════════════════════════════════════════════════
E14: 受控 OOM 的断言机制（`--max-heap` + 预期非零 rc + stats 层断言）
═══════════════════════════════════════════════════════════════════

`nogc_oom_controlled` 原来不断言 OOM 却输出 `OOM_CONTROLLED_OK`，断言只落在
**数据层**（`stamp_sum` 之类的输出值）。收口清单 E14 的原话：维度 5 的 6 个
用例全部用数据层代理替代了 stats 层断言，结果维度 5 在门禁里没有一条真正
验证 arena 语义。

受控 OOM 的能力本身是存在的（实测 `--gc=none --max-heap 8388608` ⇒
rc=1 + stderr `RE_RUNTIME: OutOfMemory: requested 408 bytes but heap limit
reached after GC`），缺的只是把它接进门禁的机制。三件事：

  1. **stats 层断言**（`nogc_oom_controlled` 实测值，写在 OOM_EXPECT 里）：
        --gc=none       collections=0  bytes_freed=0  objects_alive=60017
        --gc=mark-sweep collections=5  bytes_freed=0  objects_alive=60017
     `collections` 才是有区分度的那一项（`bytes_freed` 两边都是 0，因为整条
     链全部可达，没有可回收的）。这一条同时把 `.expected` 里那个
     `OOM_CONTROLLED_OK` 标签的误导性顶掉了 —— 门禁现在真的在验 arena。

  2. **预期中的非零 rc**：由 `expect_rc` 声明，必须**等于**约定值，不是
     「非零就算过」。非零可以是段错（0xC0000005）、栈溢��（0xC00000FD）、
     缺 DLL（0xC0000135）—— 全部都是非零。只判「非零」的断言等于没断言。

  3. **stderr 正则 + 请求字节数区间**：`RE_RUNTIME: OutOfMemory: requested
     (\d+) bytes but heap limit reached after GC`，且捕获到的请求字节数必须
     落在 `1 <= n < 65536`。上限 65536 来自该用例自己头部的设计约束
     （「单次分配 < 65536 字节」）—— 这条断言排除的是「在某个远超预期的
     地方炸掉」，同时 0 排除「正则匹配到了但数字是空的」这种假匹配。

**三次运行，不能合并**：OOM 那一次跑不完（`main.cpp` 在 `interp.run()`
返回失败时直接 `return 1`，`printGCStats()` 到不了），所以 stats 必须来自
另一次不带 `--max-heap` 的运行。这也是为什么 stats 与 golden 比对、
OOM 运行三者分开 —— 每次运行只回答一个问题。

`--max-heap` 可以从命令行覆盖表里的值（用于试别的阈值）：

    python test/run_gc_matrix.py --max-heap 4194304

用法个数**不写死**，每次从 `test/` 目录扫描（§0.1：门禁数字是移动靶，
本批实测期间就从 76 涨到了 83）。
"""
import argparse
import glob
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

TIMEOUT_VM = 8
TIMEOUT_PROBE = 20
LAUNCH_FAILED = 4294967295   # Windows「子进程根本没被启动起来」的标准返回值
DLL_NOT_FOUND_RC = 0xC0000135   # 3221225781 STATUS_DLL_NOT_FOUND

GC_IMPORT = 'import "gc";'

# 基线 exe 的已知 sha256。**只在与当前值不一致时告警，不阻断**：
#   一致 -> 静默通过（正常路径）
#   不一致 -> 说明选中的 exe 被重建过，打出来让人自己判断
# 真正会作废结论的是「跑前 vs 跑后」不一致，那个在 main() 里硬判 exit 2。
BASELINE_SHA256 = "1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79"

# 缺 DLL 时会去找的这三个（名字来自 ekoc.exe 的动态依赖，MinGW 工具链自带）
MINGW_DLLS = ("libstdc++-6.dll", "libgcc_s_seh-1.dll", "libwinpthread-1.dll")


# ══════════════════════════════════════════════════════════════════
# E5 —— ekoc.exe 解析（唯一写者就是本文件，run_all_expected.py 的同一个
# 问题归 E1a 那条线，本文件不去碰它）
# ══════════════════════════════════════════════════════════════════

def ekoc_candidates(explicit):
    """返回 (候选列表, 来源说明)。顺序即优先级，第一个能跑的胜出。"""
    if explicit:
        return [explicit], "命令行/环境变量显式指定"
    cands = [
        os.path.join(ROOT, "build", "baseline", "ekoc.exe"),
        os.path.join(ROOT, "interpreter", "ekoc.exe"),
    ]
    # 目录扫描，不写死 build 下的子目录名（并发线会新建 build/agent-*）。
    for p in sorted(glob.glob(os.path.join(ROOT, "build", "*", "ekoc.exe"))):
        if os.path.normcase(p) not in {os.path.normcase(x) for x in cands}:
            cands.append(p)
    return cands, "自动探测"


def probe_ekoc(path):
    """真的把它跑一次 `--version`。返回 (ok, rc, detail)。

    **不查文件是否存在。** 「文件存在」不等于「能跑」：本仓库的
    `interpreter/ekoc.exe` 存在、能被 stat 到，但 `interpreter/` 下 DLL 数 = 0，
    跑起来是 0xC0000135。存在性检查会把它判成可用，然后整片假红。
    """
    if not os.path.exists(path):
        return False, None, "文件不存在"
    if not os.path.isfile(path):
        return False, None, "不是文件"
    try:
        r = subprocess.run([path, "--version"], capture_output=True, text=True,
                           encoding="utf-8", errors="replace", timeout=TIMEOUT_PROBE)
    except subprocess.TimeoutExpired:
        return False, None, "--version 超时 %ds" % TIMEOUT_PROBE
    except OSError as e:
        return False, None, "无法启动: %s" % e
    if r.returncode == 0 and (r.stdout or "").startswith("ekoc "):
        return True, 0, r.stdout.strip()
    if r.returncode == DLL_NOT_FOUND_RC:
        return False, r.returncode, "rc=0xC0000135 —— **缺 DLL**，不是程序问题"
    return False, r.returncode, "rc=%s stderr=%s" % (
        r.returncode, (r.stderr or "").strip()[:120] or "<空>")


def dll_hints():
    """找到的那几个 DLL 放在哪 —— 用来给缺 DLL 的人一条照抄得走的修法。"""
    hits = []
    for d in (os.path.join(ROOT, "build", "baseline"), os.path.join(ROOT, "interpreter")):
        have = [n for n in MINGW_DLLS if os.path.exists(os.path.join(d, n))]
        if have:
            hits.append((d, have))
    return hits


def resolve_ekoc(explicit):
    """返回 (路径, 说明行列表)。全部候选都不可用时打印诊断并 sys.exit(2)。

    绝不静默换一个 exe：换了 exe 就是换了被测物。显式指定的 exe 不可用时
    **不回退**，直接报它自己的失败原因 —— 「指定了 A 却悄悄跑了 B」
    是比「报 A 跑不起来」严重得多的缺陷。
    """
    cands, how = ekoc_candidates(explicit)
    notes = ["ekoc 来源: %s" % how]
    tried = []
    for path in cands:
        ok, rc, detail = probe_ekoc(path)
        if ok:
            notes.append("ekoc: %s" % path)
            notes.append("  可用性实测: `%s --version` → %s" % (
                os.path.basename(path), detail))
            return path, notes
        tried.append((path, rc, detail))

    print("ERROR: 找不到**能跑起来**的 ekoc.exe。" if not explicit else
          "ERROR: 你指定的 ekoc.exe 跑不起来（不回退到别的 exe："
          "换了 exe 就是换了被测物）。")
    for path, rc, detail in tried:
        print("  [%s]" % path)
        print("      %s" % detail)
    if any(rc == DLL_NOT_FOUND_RC for _p, rc, _d in tried):
        print()
        print("  0xC0000135 = 缺 MinGW 运行库 DLL（ekoc.exe 是动态链接的）。")
        print("  三条修法，任选一条：")
        for d, have in dll_hints():
            print("    · 换用自带的副本：$env:EKO_BIN = '%s'" % os.path.join(d, "ekoc.exe"))
            print("        （该目录下已有 %d/%d 个 DLL: %s）" % (len(have), len(MINGW_DLLS), ", ".join(have)))
        print("    · 把工具链 bin 加进 PATH：$env:PATH = \"C:\\Environment\\cpp\\mingw64\\bin;$env:PATH\"")
        print("    · 自己拷一份过去：把 %s 拷到 ekoc.exe 所在目录" % ", ".join(MINGW_DLLS))
    print()
    print("  注意：不做这一步的话门禁会整片假红（当前语料 %d 个用例会全部失败），"
          % gate_case_count())
    print("        而那些失败全部是同一个缺 DLL 的症状，不是产品缺陷。")
    sys.exit(2)


def gate_case_count():
    """当前有多少个门禁用例（有 .expected 的 test/*.eko）。**目录扫描，不写死**。"""
    try:
        return sum(1 for f in os.listdir(HERE)
                   if f.endswith(".eko")
                   and os.path.exists(os.path.join(HERE, f[:-4] + ".expected")))
    except OSError:
        return 0


# ── EKO 现在在 main() 里解析，见 resolve_ekoc()。模块级保留这个名字是为了
#    让 run_one() 的读法不变；未解析时为 None，任何误用都会立刻炸。
EKO = None


def norm(s):
    return s.replace("\r\n", "\n").replace("\r", "\n")


# ══════════════════════════════════════════════════════════════════
# E1 —— §4.1 的 4 格矩阵
# ══════════════════════════════════════════════════════════════════
#
#   格  declared  --gc=              实际后端   判据
#   A   是        mark-sweep         GC          stdout == golden
#   B   是        none               GC(覆盖)    stdout == golden 且 stats == A 格
#   C   否        mark-sweep         GC          stdout == golden（兼容性回归）
#   D   否        none               arena       stdout == golden 且 arena 弱判据
#
# `probe` 决定本格**跑用例之前**是否先用 nogc_mode_oracle 验一次模式判据。
# B/D 必须开：A/C 是 mark-sweep 显式指定，与默认路径同族，不需要额外证明；
# `--gc=none` 是本轮唯一没有先例的路径，必须先证明它真的换了后端。
#
# `expect_backend` 是**独立声明的期望后端**，不是从 `gc` 推导的。
# 这一条是被变异测试逼出来的（见 doc/b04-E1b-matrix-cells.md §变异测试）：
# 第一版让判据跟着 `gc` 参数走，于是「把 D 格的 --gc=none 改成 mark-sweep」
# 这种变异，判据会跟着一起变，探针照样报 OK —— 断言是空的。
# 期望值必须与被测参数**互不相干**，否则验的不是「跑的是不是 arena」，
# 而是「ekoc 认不认自己传的那个参数」。
CELL_SPECS = {
    "A": {"declared": True,  "gc": "mark-sweep", "probe": False, "stats": True,
          "expect_backend": "GC"},
    "B": {"declared": True,  "gc": "none",       "probe": True,  "stats": True,
          "expect_backend": "GC"},
    "C": {"declared": False, "gc": "mark-sweep", "probe": False, "stats": False,
          "expect_backend": "GC"},
    "D": {"declared": False, "gc": "none",       "probe": True,  "stats": True,
          "expect_backend": "arena"},
}
CELLS_ENABLED = ("A", "B", "C", "D")

# B 格比较 A/B 两格 stats 时**只比这两个键**，不比 objects_alive / bytes_allocated。
#
# 理由是实测出来的，不是推测：`test_goroutine` 是并发用例，同一个后端连续跑
# 100 轮，objects_alive 自己就在 17/18 之间跳（1/100 轮不同），bytes_allocated
# 也在 322/355 之间跳（7/100）。而 collections / bytes_freed 100 轮全稳定。
# 把会自己抖的键纳入判据 = 给门禁造一个 1% 的随机红，而它与被测的性质无关。
#
# **不减断言，只是换到有区分度且稳定的键上。** 这两个键恰好就是区分后端的
# 那两个（实测 B 格若真被 `--gc=none` 覆盖，collections 会 11→0、
# bytes_freed 会 11525184→0），所以区分度一点没丢。
B_CMP_KEYS = ("collections", "bytes_freed")

# 探针判据。用阈值不写死精确值：exe 内部计数改了也不该让门禁红，
# 但「有没有区分度」这件事必须硬判 —— 无区分度时本格结论无效。
ORACLE_MIN_ALIVE_ARENA = 10000   # 实测 arena 下 30004；mark-sweep 下 1756


def oracle_criterion(expect_backend, stats):
    """探针的判据。返回 (ok, 描述)。描述是**实测值**，让人自己看得懂。

    `expect_backend` 来自 CELL_SPECS 的**独立声明**字段，不从 `--gc` 参数推导
    —— 见 CELL_SPECS 上方的注释：判据跟着被测参数走，变异测试立刻就把它测穿了。

    为什么 B 格的期望是 GC 而不是 arena：B 格是「已声明 + `--gc=none`」，
    而 §4.1 的 B 格结论恰恰是**命令行盖不住程序里的 `import "gc"`**，
    所以它的实际后端是 mark-sweep（实测 collections=11 / bytes_freed=11525184）。
    """
    got = ("collections=%s objects_alive=%s bytes_freed=%s"
           % (stats.get("collections"), stats.get("objects_alive"),
              stats.get("bytes_freed")))
    if expect_backend == "arena":
        ok = (stats.get("collections") == 0
              and stats.get("bytes_freed") == 0
              and stats.get("objects_alive", 0) >= ORACLE_MIN_ALIVE_ARENA)
        return ok, got + "（期望后端=arena，需要 collections=0 bytes_freed=0 且 objects_alive>=%d）" \
            % ORACLE_MIN_ALIVE_ARENA
    ok = stats.get("collections", 0) >= 1 and stats.get("bytes_freed", 0) >= 1
    return ok, got + "（期望后端=GC，需要 collections>=1 且 bytes_freed>=1）"


def cell_criterion(cell, stats, ref_stats):
    """本格对**单个用例**的弱判据。返回 (ok, 描述)。

    注意这些弱判据单独看是可以空的（小程序两种后端的统计块逐字节相同）。
    它们有意义的前提是本格的探针已经证明有区分度 —— 见文件头。
    """
    if cell == "D":
        ok = stats.get("collections") == 0 and stats.get("bytes_freed") == 0
        return ok, ("collections=%s bytes_freed=%s（arena 要求 0/0）"
                    % (stats.get("collections"), stats.get("bytes_freed")))
    if cell == "B":
        if ref_stats is None:
            return True, "无 A 格参照，B 格 stats=%s" % fmt_stats(stats)
        diff = [k for k in B_CMP_KEYS if stats.get(k) != ref_stats.get(k)]
        ok = not diff
        return ok, ("stats 与 A 格%s（比较键: %s；差异项: %s）"
                    % ("相同 ⇒ --gc=none 被 import \"gc\" 盖住了"
                       if ok else "不一致 ⇒ --gc=none **覆盖了** import \"gc\"",
                       ", ".join(B_CMP_KEYS),
                       ", ".join(diff) if diff else "无"))
    # A / C 格是显式 mark-sweep，没有需要额外证明的东西，但**照样把实测值
    # 打出来**：一份不能被别人重跑验证的数字等于没记录。
    return True, "stats=%s（本格显式 mark-sweep，无额外判据）" % fmt_stats(stats)


def fmt_stats(stats):
    return "collections=%s objects_alive=%s bytes_freed=%s" % (
        stats.get("collections"), stats.get("objects_alive"),
        stats.get("bytes_freed"))


STATS_MARKER = "=== GC Stats ==="


def strip_stats(text):
    """把 `=== GC Stats ===` 及其后整段从 stdout 里摘掉。

    **实测更正: `--gc-stats` 打在 stdout,不是 stderr**(与 §4.2 的描述不符,
    那是方案写于未验证状态)。后果是:
    一旦给某次运行加 `--gc-stats`,那一格的 stdout == golden 比对**必然失败**,
    且失败原因看起来像「程序输出变了」,极具误导性。所以统计块的运行必须
    与 stdout 比对分开。
    """
    i = (text or "").find(STATS_MARKER)
    return text if i < 0 else text[:i]


def parse_mode_assertion(stdout_text):
    """从 `--gc-stats` 的输出里解析后端判据，返回 dict 或 None。

    为什么解析这三项：它们是 ekoc 的 `--gc-stats` 实际打印的字段
    （`interpreter/Interpreter.hpp` 的 printGCStats）。少一项就返回 None ——
    宁可让本格判为「无法证明」，也不要拿缺项的 dict 蒙过去。
    """
    out = {}
    for key in ("collections", "bytes_freed", "objects_alive"):
        m = re.search(r"^[ \t]*%s[ \t]*:[ \t]*(\d+)[ \t]*$" % key,
                      stdout_text or "", re.M)
        if not m:
            return None
        out[key] = int(m.group(1))
    return out or None


# ══════════════════════════════════════════════════════════════════
# E14 —— 受控 OOM 的期望表
# ══════════════════════════════════════════════════════════════════
#
# 表是 runner 侧的**机制**；`test/*.eko` / `test/*.expected` 的改动归 E5 那条线。
# E5 线要接一个自己的 OOM 用例，就在下面加一条，并在这条线报告里照抄格式。
#
# 字段：
#   max_heap        传给 `--max-heap` 的字节数
#   expect_rc       **必须等于**的退出码（非零 ≠ 通过，见文件头）
#   oom_stderr      stderr 必须完整匹配的正则（捕获组 1 = 请求字节数）
#   requested_range 请求字节数的合法区间。排掉「在远超预期的地方炸掉」
#   stats_by_gc     stats 层断言：分后端。实测值写死在这里，不是推导
#
# nogc_oom_controlled 的实测（2026-10-01，基线 exe 1992e8cc…0fcf79）：
#   --gc=none --gc-stats                  collections=0 bytes_freed=0 objects_alive=60017
#   --gc=mark-sweep --gc-stats            collections=5 bytes_freed=0 objects_alive=60017
#   --gc=none --max-heap 8388608          rc=1 stderr=RE_RUNTIME: OutOfMemory: requested 408 bytes
#   --gc=mark-sweep --max-heap 8388608    rc=1 stderr=RE_RUNTIME: OutOfMemory: requested 408 bytes
# 请求区间的上限取该用例自己头部的设计约束「单次分配 < 65536 字节」。
OOM_EXPECT = {
    "nogc_oom_controlled.eko": {
        "max_heap": 8388608,
        "expect_rc": 1,
        "oom_stderr": (r"RE_RUNTIME: OutOfMemory: requested (\d+) bytes"
                       r" but heap limit reached after GC"),
        "requested_range": (1, 65536),
        "stats_by_gc": {
            "none": {"collections": 0, "bytes_freed": 0},
            "mark-sweep": {"collections": 5, "bytes_freed": 0},
        },
    },
}


# ── §3.4 哪些用例不该声明 GC ─────────────────────────────────────────
# 判据来自 §3.4 的三行伪码，全部可自动化，不靠人肉挑。
# 下面每条 skip reason 都会在汇总里打出来，避免「谁被跳过了」变成黑箱。
SKIP_NOGC_PREFIX = "nogc_"
# 断言依赖编译期错误的用例：错误路径与内存策略无关。
# 故意写坏语料的 test_bad / test_bad_bare 本来就没有 .expected、不在门禁内，
# 名单留在这里是为了将来有人给它们补 golden 时不必重新想一遍。
COMPILE_ERROR_CASES = {"test_bad.eko", "test_bad_bare.eko"}


def declare_decision(name, src):
    """返回 (是否声明, 原因)。"""
    if name.startswith(SKIP_NOGC_PREFIX):
        return False, "nogc_ 前缀（它就是无 GC 用例，声明了就自相矛盾）"
    if 'import "' in src:
        return False, "源码已有 import（它已经在测 import 路径）"
    if name in COMPILE_ERROR_CASES:
        return False, "依赖编译期错误（错误路径与内存策略无关）"
    return True, ""


def is_unordered(src):
    # 与 run_all_expected.py 的 UNORDERED_MARKERS 同源。少任何一行或多出任何
    # 一行，排序后仍然会被抓出来；只是不校验行序 —— `go` 起的协程是真并发，
    # 打印顺序天生不确定。
    return any(m in src for m in ("diff: unordered", "输出顺序无关"))


def lexical_preflight(src):
    """粗扫一遍括号/引号是否配对，**只告警不否决**。

    §3.2 的唯一约束是「文件末行不能处于未闭合的多行结构内」，§3.2 明确
    要求「逐例用解析器验证，不靠目测」。真正的判定器是 ekoc 自己：
    追加后的临时文件必须 rc=0 且 stdout 与 golden 一致 —— 那才是权威判据。
    这个粗扫只是给失败归因用。

    扫不出来**不代表**文件安全。所以它只 print，不改变判定。
    """
    pairs = {")": "(", "]": "[", "}": "{"}
    stack = []
    i, n = 0, len(src)
    while i < n:
        c = src[i]
        if c == "/" and i + 1 < n and src[i + 1] == "/":
            while i < n and src[i] != "\n":
                i += 1
            continue
        if c == "/" and i + 1 < n and src[i + 1] == "*":
            j = src.find("*/", i + 2)
            i = n if j < 0 else j + 2
            continue
        if c == '"':
            i += 1
            while i < n and src[i] != '"':
                i += 2 if src[i] == "\\" else 1
            i += 1
            continue
        if c in "([{":
            stack.append(c)
        elif c in ")]}":
            if not stack or stack.pop() != pairs[c]:
                return "括号不配对（%s）" % c
        i += 1
    if stack:
        return "未闭合的 %s" % stack[-1]
    if src.count('"') % 2:
        return '疑似未闭合的字符串'
    return None


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def corpus_manifest():
    """test/*.eko 的 (名字 -> sha256)，用于证明「语料一个字节都没改」。"""
    out = {}
    for name in sorted(os.listdir(HERE)):
        if name.endswith(".eko"):
            out[name] = sha256_file(os.path.join(HERE, name))
    return out


def run_one(path, gc_mode, stats=False, max_heap=None, timeout=None):
    """跑一个用例，返回 (rc, stdout, stderr)；rc 为 'TIMEOUT' 表示超时。

    LAUNCH_FAILED 时重试一次：那个返回值只说明「进程没起来」，与程序对错无关。

    `stats=True` 加 `--gc-stats`（统计块在 stdout，见 strip_stats 的注释）。
    `max_heap` 加 `--max-heap N`（受控 OOM，见 OOM_EXPECT）。

    每次运行只回答一个问题，所以参数是正交的，不做「一次全带」的优化 ——
    混在一起之后失败归因会变得不可能。
    """
    args = [EKO, "--gc=" + gc_mode, "--no-cache"]
    if stats:
        args.append("--gc-stats")
    if max_heap is not None:
        args += ["--max-heap", str(max_heap)]
    args.append(path)
    last = ("TIMEOUT", "<hung>", "")
    for attempt in (1, 2):
        try:
            r = subprocess.run(args, capture_output=True, text=True,
                               encoding="utf-8", errors="replace",
                               timeout=timeout or TIMEOUT_VM, cwd=ROOT)
        except subprocess.TimeoutExpired:
            return "TIMEOUT", "<hung>", ""
        if r.returncode != LAUNCH_FAILED:
            return r.returncode, r.stdout, r.stderr
        last = (r.returncode, r.stdout, r.stderr)
        if attempt == 1:
            print("  [retry] %s: 首次 rc=%d（子进程未能启动），重试"
                  % (os.path.basename(path), LAUNCH_FAILED), file=sys.stderr)
            time.sleep(1.0)
    return last


def compare(exp, got, unordered):
    if unordered:
        return "\n".join(sorted(exp.split("\n"))), "\n".join(sorted(got.split("\n")))
    return exp, got


def show_diff(exp, got):
    e, g = exp.splitlines(), got.splitlines()
    for i in range(max(len(e), len(g))):
        a = e[i] if i < len(e) else "<missing>"
        b = g[i] if i < len(g) else "<missing>"
        if a != b:
            print("    line %d: expected=%r  got=%r" % (i + 1, a, b))


# ── 模式探针 ─────────────────────────────────────────────────────────

ORACLE_CASE = "nogc_mode_oracle.eko"


def cell_paths(cell, work):
    """本格要跑的两个临时副本的路径。"""
    spec = CELL_SPECS[cell]
    return (os.path.join(work, "oracle_%s.eko" % cell),
            os.path.join(work, "case_%s.eko" % cell))


def write_probe_variant(work, declared, tag):
    """把 nogc_mode_oracle 按 declared 合成一份副本，返回路径。"""
    src = open(os.path.join(HERE, ORACLE_CASE), encoding="utf-8",
               errors="replace").read()
    if declared:
        src += ("" if src.endswith("\n") else "\n") + GC_IMPORT + "\n"
    p = os.path.join(work, tag)
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(src)
    return p


def verify_cell_backend(cell, work):
    """跑用例之前先证明本格的模式判据有区分度。返回 (ok, 行列表)。

    探针本身也必须 rc==0 且 stdout 与它的 .expected 一致 —— 探针坏了的时候
    不能让它「因为跑不起来所以恰好没有反证」而蒙过去。
    """
    spec = CELL_SPECS[cell]
    lines = []
    if not os.path.exists(os.path.join(HERE, ORACLE_CASE)):
        return False, ["%s 格需要探针 %s，但该文件不存在" % (cell, ORACLE_CASE)]
    p = write_probe_variant(work, spec["declared"], "oracle_%s.eko" % cell)
    rc, out, err = run_one(p, spec["gc"], stats=True, timeout=TIMEOUT_PROBE)
    if rc != 0:
        return False, ["%s 格探针 rc=%s（探针本身坏了，不能用它证明模式）%s"
                       % (cell, rc, ("  stderr=" + err.strip()[:120]) if err.strip() else "")]
    stats = parse_mode_assertion(out)
    if stats is None:
        return False, ["%s 格探针没打出可解析的 --gc-stats 块" % cell]
    exp_path = os.path.join(HERE, ORACLE_CASE[:-4] + ".expected")
    if not os.path.exists(exp_path):
        return False, ["%s 格探针 %s 没有 .expected，无法校验探针本身是否可信"
                       % (cell, ORACLE_CASE)]
    exp = norm(open(exp_path, encoding="utf-8", errors="replace").read())
    plain = norm(strip_stats(out))
    if plain != exp:
        return False, ["%s 格探针 stdout 与 .expected 不一致（探针不可信）" % cell]
    ok, detail = oracle_criterion(spec["expect_backend"], stats)
    lines.append("  %s 格探针 %s declared=%s --gc=%s → %s  %s"
                 % (cell, ORACLE_CASE, "是" if spec["declared"] else "否",
                    spec["gc"], detail, "OK" if ok else "**后端与期望不符**"))
    return ok, lines


# ── E14：受控 OOM 的断言 ─────────────────────────────────────────────

def check_oom(name, spec, gc_mode, stderr_text, rc, max_heap):
    """一次受控 OOM 运行的断言。返回 (ok, 描述行列表)。

    三个断言，一个都不能少：
      · rc **等于**约定值（不是「非零就算过」——非零也可能是段错/栈溢��/缺 DLL）
      · stderr 完整匹配 OutOfMemory 正则（否则 OOM 是「恰好」而不是「受控」）
      · 捕获到的请求字节数落在区间内（排除在远超预期处炸掉、以及假匹配）
    """
    lines = []
    ok = True
    if rc != spec["expect_rc"]:
        return False, ["期望 rc=%d 实得 rc=%s（**等于**才算过："
                       "0xC0000005 段错 / 0xC00000FD 栈溢出 / 0xC0000135 缺 DLL 也都是非零）"
                       % (spec["expect_rc"], rc)]
    m = re.search(spec["oom_stderr"], stderr_text or "")
    if not m:
        return False, ["rc 对了但 stderr 不匹配 `%s`；实测 stderr=%s"
                       % (spec["oom_stderr"], (stderr_text or "<空>").strip()[:200])]
    lo, hi = spec["requested_range"]
    n = int(m.group(1))
    if not (lo <= n < hi):
        return False, ["OOM 请求字节数=%d 不在 [%d, %d) 内 —— "
                       "上限来自该用例「单次分配 < %d 字节」的设计约束"
                       % (n, lo, hi, hi)]
    lines.append("受控 OOM: --max-heap %d → rc=%d（= 约定值）  "
                 "stderr=OutOfMemory: requested %d bytes（∈ [%d,%d)）"
                 % (max_heap, rc, n, lo, hi))
    return ok, lines


def check_oom_stats(spec, gc_mode, stats):
    """stats 层断言。返回 (ok, 描述)。

    这一条是 E14 的正事：把断言从数据层代理（`OOM_CONTROLLED_OK` 之类的
    打印值）换成真正的 GC 统计。分后端写死，因为两种后端的真值不同 ——
    用同一个判据套两格就等于把差异抹掉。
    """
    want = spec["stats_by_gc"][gc_mode]
    diffs = ["%s: 期望 %s 实得 %s" % (k, want[k], stats.get(k))
             for k in want if stats.get(k) != want[k]]
    ok = not diffs
    return ok, ("stats 层(%s) collections=%s bytes_freed=%s objects_alive=%s"
                % (gc_mode, stats.get("collections"), stats.get("bytes_freed"),
                   stats.get("objects_alive")) + ("  OK" if ok else "  **不符**"))


def main():
    global EKO
    ap = argparse.ArgumentParser(
        description="§4.1 双模式门禁（4 格全开）：在临时工作区里合成带/不带 "
                    "import \"gc\" 的副本，stdout 与原 .expected 逐字节比对。"
                    "B/D 格额外断言 --gc=none 真的换了后端。语料零改动。")
    ap.add_argument("--only", help="只跑文件名含该子串的用例（排查用）")
    ap.add_argument("--list", action="store_true",
                    help="只打印每个用例走哪几格，不实际运行")
    ap.add_argument("--cells", default=",".join(CELLS_ENABLED),
                    help="要开哪几格，逗号分隔，默认全开（%s）"
                         % ",".join(CELLS_ENABLED))
    ap.add_argument("--eko", default=os.environ.get("EKO_BIN"),
                    help="指定 ekoc.exe（不可用时报错，不静默回退）")
    ap.add_argument("--max-heap", type=int, default=None,
                    help="覆盖 OOM_EXPECT 表里的 --max-heap 值（用于试别的阈值）")
    ap.add_argument("--show-mode", action="store_true",
                    help="把每个用例的模式断言也打出来（默认只打失败的）")
    args = ap.parse_args()

    cells = tuple(c.strip().upper() for c in args.cells.split(",") if c.strip())
    bad = [c for c in cells if c not in CELL_SPECS]
    if bad:
        print("ERROR: 未知格 %s。可用: %s" % (",".join(bad), ",".join(CELL_SPECS)))
        return 2

    # ── E5：解析 exe。「存在」不算「能跑」，所以这里真的跑一次 --version ──
    EKO, notes = resolve_ekoc(args.eko)
    for n in notes:
        print(n)

    # ── §3.3 约束 3：跑前跑后比对 exe ──
    sha_before = sha256_file(EKO)
    if sha_before != BASELINE_SHA256:
        print("WARN: 选中的 exe sha256 与已知基线不同，可能被重建过")
        print("      已知 %s" % BASELINE_SHA256)
        print("      当前 %s" % sha_before)
    else:
        print("sha256 跑前 = %s" % sha_before)
    print("cwd  = %s" % ROOT)
    print("格子 = %s" % ",".join(cells))

    # 语料清单：跑完再算一次，不一致就说明有人在本轮里改了 test/*.eko。
    before = corpus_manifest()

    names = sorted(f for f in os.listdir(HERE)
                   if f.endswith(".eko")
                   and os.path.exists(os.path.join(HERE, f[:-4] + ".expected")))
    if args.only:
        names = [n for n in names if args.only in n]
    if not names:
        print("没有匹配的用例")
        return 0

    # §3.3 约束 1：临时工作区必须有 lib/ 邻居，否则 test_import / test_native_gaps
    # 会报 `无法找到模块: math.eko`。整棵 lib/ 复制，不逐个文件。
    work = tempfile.mkdtemp(prefix="eko-gcmatrix-")
    if os.path.isdir(os.path.join(HERE, "lib")):
        shutil.copytree(os.path.join(HERE, "lib"), os.path.join(work, "lib"))

    probe_lines = []
    results = {}
    skip_reasons = {}
    try:
        # ── E1 第一层：跑用例之前先证明每格有区分度 ──
        backend_ok = True
        for cell in cells:
            if not CELL_SPECS[cell]["probe"]:
                continue
            ok, lines = verify_cell_backend(cell, work)
            probe_lines += lines
            if not ok:
                backend_ok = False
                break
        for ln in probe_lines:
            print(ln)
        if not backend_ok:
            print()
            print("P0: 模式探针的后端与本格期望不符。")
            print("    探针无区分度时，本格那些「collections==0」的弱判据是**空的** ——")
            print("    小程序在两种后端下统计块逐字节相同（实测 collections:0 / "
                  "objects_alive:4），")
            print("    断言恒为真却什么都没证明。所以这里不报绿，直接 exit 2。")
            print("    看上面那行探针输出区分两种情况：真的换了后端 = 产品结论；")
            print("    没换 = 本格的 expect_backend 声明错了。")
            return 2

        cell_counts = {c: 0 for c in cells}
        oom_checked = 0
        for name in names:
            src = open(os.path.join(HERE, name), encoding="utf-8",
                       errors="replace").read()
            declared, why = declare_decision(name, src)
            unordered = is_unordered(src)
            exp_raw = norm(open(os.path.join(HERE, name[:-4] + ".expected"),
                                encoding="utf-8", errors="replace").read())
            # E14：这个用例有受控 OOM 期望吗？
            oom_spec = OOM_EXPECT.get(name)
            max_heap = (args.max_heap if args.max_heap is not None
                        else (oom_spec["max_heap"] if oom_spec else None))
            ref_stats = None          # A 格的 stats，供 B 格做相等性比较
            per_cell = {}

            for cell in cells:
                spec = CELL_SPECS[cell]
                if spec["declared"] != declared:
                    continue
                cell_counts[cell] += 1
                if args.list:
                    per_cell[cell] = {"status": "OK", "rc": 0, "cell": cell,
                                      "got": None, "err": "", "warn": None,
                                      "mode": None, "mode_ok": True,
                                      "mode_why": "", "notes": []}
                    continue

                # ── 合成副本 ──
                # 追加在**末尾**而不是开头：行号零位移（§3.1 实测开头插入全部 +1），
                # 且 import 本来就能放文件中部（实测 test_native_gaps.eko:68）。
                patched = src
                if spec["declared"]:
                    patched += ("" if src.endswith("\n") else "\n") + GC_IMPORT + "\n"
                tmp_path = os.path.join(work, name)
                with open(tmp_path, "w", encoding="utf-8", newline="\n") as f:
                    f.write(patched)

                warn = lexical_preflight(patched)

                # 运行 1：与 golden 比对。**绝不带 --gc-stats**（统计块在 stdout，
                # 带了就必然不等，且失败原因极具误导性）。
                rc, out, err = run_one(tmp_path, spec["gc"])
                got = norm(strip_stats(out))
                exp_cmp, got_cmp = compare(exp_raw, got, unordered)

                rec = {"cell": cell, "rc": rc, "got": got_cmp, "err": err,
                       "warn": warn, "mode": None, "mode_ok": True,
                       "mode_why": "", "notes": []}

                if rc == "TIMEOUT":
                    rec["status"] = "TIMEOUT"
                elif rc == 0 and got_cmp == exp_cmp:
                    rec["status"] = "OK"
                elif rc == 0:
                    rec["status"] = "MISMATCH"
                else:
                    rec["status"] = "ERROR(rc=%s)" % rc

                # 运行 2：stats。本格需要判定后端时跑；OOM_EXPECT 里的用例
                # **无论哪一格都要跑** —— E14 的 stats 层断言分后端写死真值
                # （none 与 mark-sweep 的 collections 不同），不跑就没得比。
                if (spec["stats"] or oom_spec) and rc != "TIMEOUT":
                    src_, sout, _ = run_one(tmp_path, spec["gc"], stats=True)
                    stats = parse_mode_assertion(sout)
                    rec["mode"] = stats
                    if stats is None:
                        # 分两种情况，**不许混**：
                        #   本格那次运行本身就失败了 → 根因是那个失败（编译错、
                        #     运行错），不是模式断言。把 status 改成 MODE_FAIL
                        #     会把真正的错误盖掉，排查方向直接被带偏。
                        #   本格那次成功了但统计块解析不出来 → 这才是模式断言的锅。
                        rec["mode_ok"] = False
                        rec["mode_why"] = ("--gc-stats 没打出可解析的块"
                                           + ("（本格运行本身已失败 rc=%s，"
                                              "根因是那个失败不是模式断言）" % rc
                                              if rc != 0 else ""))
                        if rc == 0:
                            rec["status"] = "MODE_FAIL"
                    elif cell == "A":
                        ref_stats = stats
                        rec["mode_why"] = ("stats=%s" % (
                            "collections=%d objects_alive=%d bytes_freed=%d"
                            % (stats["collections"], stats["objects_alive"],
                               stats["bytes_freed"])))
                    else:
                        # 变量名不叫 why：那会把外层 declare_decision 的
                        # why 覆盖掉，汇总里的「谁被跳过」就变成模式判据文本。
                        ok, mode_why = cell_criterion(cell, stats, ref_stats)
                        rec["mode_ok"] = ok
                        rec["mode_why"] = mode_why
                        if not ok and rec["status"] == "OK":
                            rec["status"] = "MODE_FAIL"

                # 运行 3：受控 OOM（E14）
                if oom_spec and rc != "TIMEOUT":
                    orc, _oout, oerr = run_one(tmp_path, spec["gc"],
                                               max_heap=max_heap,
                                               timeout=TIMEOUT_VM * 3)
                    ok, notes_ = check_oom(name, oom_spec, spec["gc"], oerr,
                                           orc, max_heap)
                    rec["oom_ok"] = ok
                    rec["notes"] += notes_
                    if not ok:
                        rec["status"] = "OOM_FAIL"
                    # stats 层断言（OOM 那一次跑不到 printGCStats，所以用运行 2
                    # 的统计块；OOM_EXPECT.stats_by_gc 里写的是实测真值）
                    if rec["mode"] is not None:
                        sok, sdesc = check_oom_stats(oom_spec, spec["gc"], rec["mode"])
                        rec["notes"].append(sdesc)
                        if not sok:
                            rec["status"] = "OOM_STATS_FAIL"
                            rec["mode_ok"] = False
                    oom_checked += 1

                per_cell[cell] = rec

            results[name] = {"declared": declared, "why": why,
                             "cells": per_cell}
            if not declared:
                skip_reasons.setdefault(why, []).append(name)
    finally:
        shutil.rmtree(work, ignore_errors=True)

    # ── 逐用例输出（失败 + 预检告警）──
    for name in names:
        r = results[name]
        for cell in cells:
            rec = r["cells"].get(cell)
            if rec is None:
                continue
            # E14 的 OOM 断言**默认就打印**：它每轮只跑 2 次，不打印的话
            # 「断言到底跑没跑」和「打印不出来」看起来一模一样。
            always = bool(rec["notes"]) or (args.show_mode and rec.get("mode"))
            if rec["status"] == "OK" and not rec["warn"] and not always:
                continue
            print("[%s] %-30s cell=%s rc=%s" % (rec["status"], name, cell, rec["rc"]))
            if rec.get("mode") is not None or rec["mode_why"]:
                print("    模式断言: %s" % rec["mode_why"])
            for n in rec["notes"]:
                print("    %s" % n)
            if rec["warn"]:
                print("    preflight: %s（不否决，只提示追加点可能落在未闭合结构里）"
                      % rec["warn"])
            if rec["status"] == "TIMEOUT":
                print("    程序挂死（%ds 内没退出）" % TIMEOUT_VM)
            elif rec["status"] == "MISMATCH":
                exp_raw = norm(open(os.path.join(HERE, name[:-4] + ".expected"),
                                    encoding="utf-8", errors="replace").read())
                unordered = is_unordered(open(os.path.join(HERE, name),
                                              encoding="utf-8",
                                              errors="replace").read())
                exp_cmp, _ = compare(exp_raw, rec["got"], unordered)
                show_diff(exp_cmp, rec["got"])
            elif rec["status"] != "OK" and (rec["err"] or "").strip():
                print("    stderr: %s" % rec["err"].strip()[:200])

    # ── 汇总 ──
    total = sum(len(results[n]["cells"]) for n in names)
    passed = sum(1 for n in names for r in results[n]["cells"].values()
                 if r["status"] == "OK")
    print()
    for cell in cells:
        spec = CELL_SPECS[cell]
        label = {"A": "已声明 + --gc=mark-sweep → GC",
                 "B": "已声明 + --gc=none → GC（命令行被 import 覆盖）",
                 "C": "不声明 + --gc=mark-sweep → GC（兼容性回归）",
                 "D": "不声明 + --gc=none → arena"}[cell]
        print("  %s 格 %-46s %3d" % (cell, label, cell_counts[cell]))
    for why in sorted(skip_reasons):
        print("      不声明（§3.4 排除，跑原文件）           %3d  %s"
              % (len(skip_reasons[why]), why))
    print()
    # 只有 D 格的实际后端是 arena。B 格虽然传了 --gc=none，但 §4.1 的 B 格结论
    # 恰恰是「命令行盖不住 import \"gc\"」，实测它的后端是 mark-sweep ——
    # 把它算进 arena 覆盖率会虚报。E1 的「arena 覆盖率」只认 D 格这一列。
    print("  arena 后端实跑用例数（D 格，--gc=none 且不声明）%3d" % cell_counts.get("D", 0))
    print("  --gc=none 传参但实际后端仍是 GC 的用例（B 格）   %3d"
          % cell_counts.get("B", 0))
    print("  受控 OOM 断言已执行次数                       %3d" % oom_checked)
    print()
    print("==== %d runs: %d passed / %d failed (%s) ===="
          % (total, passed, total - passed, "/".join(cells)))

    after = corpus_manifest()
    if before != after:
        changed = sorted(set(before) ^ set(after)) or \
            [k for k in before if before[k] != after.get(k)]
        print("P0: 语料被改了：%s" % ", ".join(changed))
        return 2
    print("     语料 test/*.eko sha256 跑前跑后一致（%d 个文件）" % len(before))

    sha_after = sha256_file(EKO)
    if sha_after != sha_before:
        print("P0: ekoc.exe 在本轮期间被替换（跑前 %s / 跑后 %s），"
              "整轮结论作废" % (sha_before[:16], sha_after[:16]))
        return 2
    print("     ekoc.exe sha256 跑后 = %s（与跑前一致，本轮结论有效）" % sha_after)

    return 0 if passed == total else 1


if __name__ == "__main__":
    sys.exit(main())