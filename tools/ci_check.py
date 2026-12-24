#!/usr/bin/env python3
# -*- coding: utf-8 -*-
r"""ekolang CI 门禁 —— 把「多少个用例通过了」变成一个不能随口乱说的数字。

── 为什么需要这个 ──────────────────────────────────────────────

现状是每个数字都要手工跑一遍、手工看一遍:VM 跑一遍、native 跑一遍、
再手工数一遍 72 个用例的通过/失败,还要自己判断「这个通过是真的还是框架误判」。
实测这个循环里已经出过好几次错:引用过期数字、把 `(vm)` 标记当成含 native、
宣称「native 零验证」而它其实一直在跑。

更糟的是**看不见的东西不会被数**。`test/verify-ekolang-testsuite.md` 查明
`run_all_expected.py:149-150` 会把没有 `.expected` 的 `.eko` 静默跳过 ——
38 个用例一次都没跑过,而汇总行 `==== 72 cases ====` 读起来像整个套件就 72 个。
手工跑很难发现这类信息不对称,自动化一进门禁就会天天报。

本脚本把三个数据源合成**一个**摘要,并给退出码三种含义:
    0  全绿
    1  有用例失败
    2  有框架层问题（静默跳过 / 解析失败 / 数据源互不自洽）—— 以前没有这一档

── 复用什么、不复用什么 ────────────────────────────────────────

**不复制任何判定逻辑。** 三个数据源各自跑,本脚本只做解析与交叉归因:

  test\run_all_expected.py --target both   → 逐例 vm=状态 / native=状态
  test\diff_backends.py                    → 逐例 一致/分歧/均拒绝/不可判定
  test\.expected-audit.md                  → golden 分级 L1..L4（可选，缺席降级）
  目录扫描（复刻 run_all:149-150 的口径）   → 静默跳过清单

**这里有一条必须说清的债**:两个 runner 都只输出人类可读文本,没有 `--json`
（本脚本已列 P1）。所以本脚本只能正则解析它们的 `====` 汇总行和表格行 ——
**格式一改就会静默误解析**。缓解办法见 `parse_*` 里的「解析数对不上就报错」,
但根治要动那两个文件,不在本任务授权范围内,只写进报告。

── 逐例分类（本脚本的核心产出）────────────────────────────────

单看「VM 通过」不够:两端共享同一个误解时,互相印证等于没验证。
把三个信号放在一起才能把这类假绿揪出来:

  vm_ok   逐例 VM 是否匹配 golden      (run_all --target both)
  nat_ok  逐例 native 是否匹配 golden  (同上)
  agree   逐例 VM 与 native 输出是否相同 (diff_backends)

  PASS            两侧都匹配 golden 且两端输出一致   ← 唯一可信的通过
  FORK            只有一侧匹配 golden               ← 一侧对一侧错，golden 抓到了
  BOTH_WRONG_SAME 两侧都不匹配 golden 但两端一致     ← **共享误解**。这一档
                  diff_backends 结构上抓不到（它只比两端），
                  只有 golden 能抓，而 golden 也可能一起错。
  BOTH_WRONG_DIFF 两侧都不匹配 golden 且两端也不同
  ANOMALY         两侧都匹配 golden 但 diff_backends 判「分歧」
                  ← **框架不自洽**：两边都逐行等于同一个 golden，不可能不等。
                  唯一可能的解释是两边归一化口径不同（P1）。
  NOT_CORROBORATED 匹配 golden 但没拿到差分结论（不在 diff_backends 范围）
  CANNOT_TELL     至少一侧没跑起来 / 两侧均拒绝

── 用法 ──────────────────────────────────────────────────────

  python tools\ci_check.py                # 全量（run_all both ≈4min + 差分 ≈6min）
  python tools\ci_check.py --quick        # 只跑 VM（≈3s），native/差分标「未运行」
  python tools\ci_check.py --strict       # 把 P1 框架问题也升级为 exit 2
  python tools\ci_check.py --only slice   # 只跑名字含 slice 的用例（排查用）
  python tools\ci_check.py --json         # 额外产出机器可读结果（修我自己的债）
  python tools\ci_check.py --no-reuse-diff  # 强制重跑差分，不复用旧报告

退出码：
  0  全绿
  1  有用例失败（任一逐例分类非 PASS / NOT_CORROBORATED）
  2  框架层问题：静默跳过 > 0 / 解析失败 / 两份数据源 ekoc 指纹不一致 /
     出现 ANOMALY / 前置检查失败。--strict 额外把 P1 项也升到 2。

── 纪律 ──────────────────────────────────────────────────────

本脚本**只读**。不改 `test\run_all_expected.py`、不改任何 `.expected`、
不改 `interpreter\` 下任何源码、不改 `test\diff_backends.py`。
只往 `build\agent-ci\` 和显式 `--out` 路径写自己的报告。
"""
import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
import time

# 「被测二进制比源码旧」门禁（2026-10-01 新增）。同目录模块，直接 import；
# sys.path 兜底是为了让 ci_check.py 被别处当库 import 时也能找到。
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
try:
    import check_build_freshness as _freshness
except ImportError:      # 模块丢了就当「查不了」，绝不静默当通过
    _freshness = None

# 控制台是 GBK，而摘要里有中文和记号。直接 write() 会抛 UnicodeEncodeError
# 把整轮结果丢掉 —— 跑完了却没输出是最坏的结果。权威副本永远是最后写出的
# utf-8 文件。这里照抄 diff_backends.py:73-77 的做法。
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except AttributeError:
    pass

HERE = os.path.dirname(os.path.abspath(__file__))          # .../ekolang/tools
ROOT = os.path.dirname(HERE)                               # .../ekolang
TESTDIR = os.path.join(ROOT, "test")
RUN_ALL = os.path.join(TESTDIR, "run_all_expected.py")
DIFF_BK = os.path.join(TESTDIR, "diff_backends.py")
MANIFEST_CHK = os.path.join(TESTDIR, "verify_expected_manifest.py")
MANIFEST_JSON = os.path.join(TESTDIR, ".expected-manifest.json")
AUDIT_MD = os.path.join(TESTDIR, ".expected-audit.md")
CI_ART = os.path.join(ROOT, "build", "agent-ci")
DIFF_ART = os.path.join(ROOT, "build", "agent-diff", "artifacts")
DIFF_REPORT = os.path.join(DIFF_ART, "diff_backends_report.txt")


def find_ekoc():
    """优先 EKO_BIN，其次 interpreter/ekoc.exe，与两个 runner 的口径一致。"""
    return os.environ.get("EKO_BIN") or os.path.join(ROOT, "interpreter", "ekoc.exe")


def disp_rel(path):
    """给「显示用的相对路径」兜底，理由与 verify_expected_manifest.py 同款。

    os.path.relpath 遇到跨盘符会抛 `ValueError: path is on mount 'D:', start on
    mount 'C:'`。这不是沙箱才有的场景：并发线换被测二进制是常规操作，
    `$env:EKO_BIN` 指向另一个盘上的构建产物完全正常。

    实测后果（本轮撞到）：不带这个兜底时，ci_check 在 main() 里
    `relpath(ekoc, ROOT)` 处抛未捕获异常 → **整个门禁带 traceback 死掉**，
    退出码 1，而报告文件根本没写出来。**崩掉不等于拦住** —— 它把「门禁红了」
    伪装成「门禁崩了」，把归因彻底搅乱。所以这里不能裸调 relpath。
    """
    try:
        return os.path.relpath(path, ROOT)
    except ValueError:
        return path


def fingerprint(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        h.update(f.read())
    return h.hexdigest()[:12]


def _dir_signature(d):
    """目录内容指纹（只看文件名与大小，不读内容 —— 要快）。

    用来回答「我跑的这两分钟里，别人有没有往 test/ 里塞用例」。并发 session
    正在加测试文件，这不罕见 —— 而本脚本开头那句「test/ 下 .eko 共 N 个」
    只是某一瞬间的快照。
    """
    h = hashlib.sha256()
    for name in sorted(os.listdir(d)):
        p = os.path.join(d, name)
        try:
            h.update(("%s:%d" % (name, os.path.getsize(p))).encode("utf-8"))
        except OSError:
            continue
    return h.hexdigest()[:12]


# ═══════════════════════════════════════════════════════════════
# 1. 发现用例 —— 必须与 run_all_expected.py:149-150 逐字对齐
# ═══════════════════════════════════════════════════════════════

def discover():
    """复刻 run_all_expected.py:149-150 的口径，返回 (gated, no_golden, orphan)。

    口径差异会造成「同一个数字对不上」，所以这里故意逐字照抄：
      有基线 = .eko 结尾 **且** 同名 .expected 存在
    注意 run_all 不要求 test_ 前缀；diff_backends:290-291 要求。
    """
    all_eko = sorted(f for f in os.listdir(TESTDIR) if f.endswith(".eko"))
    exp_names = set(f for f in os.listdir(TESTDIR) if f.endswith(".expected"))
    gated, no_golden = [], []
    for f in all_eko:
        (gated if f[:-4] + ".expected" in exp_names else no_golden).append(f)
    # 孤儿基线：有 .expected 没有同名 .eko，永远不会被任何 runner 比对
    orphan = sorted(exp_names - set(f[:-4] + ".expected" for f in all_eko))
    return all_eko, gated, no_golden, orphan


# ═══════════════════════════════════════════════════════════════
# 2. golden 分级 —— 读 .expected-audit.md，缺席时诚实降级
# ═══════════════════════════════════════════════════════════════

# golden 分级是**按章节**组织的（`## 2. L1 —— 独立算出（38 个）` 之后
# 才列举文件），不是每行一个文件。所以解析器要跟踪「当前处于哪一层」。
RE_TIER_SECTION = re.compile(r"^##\s*\d+\.\s*L([1-4])\b")
RE_TOKEN = re.compile(r"\b(test[_A-Za-z0-9]*)\b")
# 区间写法：§2.2 里的 `test_unit01..10_*`
RE_RANGE = re.compile(r"\b((?:test[_A-Za-z0-9]*?))(\d{2})\.\.(\d{2})_\*")
# §6 的发现标题，形如 `### 🔴 P0-A：xxx`
RE_AUDIT_FINDING = re.compile(
    r"^###\s*(?:🔴|🟡|🟢)?\s*\**(P[01]-[A-Z])\**[：:]\s*(.+?)\s*$")


# §0 汇总表：`| **L1** | ... | **38**（新增 28 + 原有 10） | ... |`
# 这是审计作者自己手工清点的数字，**比任何逐例解析都权威**。
# §0 汇总表实测行形如：
#   | **L1** 独立算出可证明正确 | **38**（本次 +28，原有 10） | ✅ ... |
#   | **L4** 已污染 | **0 可证明** | — |
# 数字可能被 `**` 包住、后面可能跟中文括注，所以只取紧贴的首个整数。
#
# ⚠ 必须用 finditer + 逐行 match，不能用 findall —— 文档里大量形如
# `| test_num_semantics | 40 | **规范 L1100-1107** ... |` 的表格行会命中同一个
# 「首列 + 第二列数字」形状（`test_` 开头的列名 + 断言数 40）。findall 会把
# 这些也算进去，得到一份被污染的计数。逐行 match 后再要求首列**恰为** L1..L4
# 才收，这样只认真正的汇总行。
RE_SUMMARY_ROW = re.compile(r"^\|\s*\**(L[1-4])\**[^|]*\|\s*\**(\d+)(?!\d)")


def load_audit(gated):
    """读 test/.expected-audit.md，取三样东西。

    1. §0 汇总表里作者手工清点的 L1..L4 计数 —— **权威数字**。
    2. 逐例分级（按章节解析）—— 用于判断「某一条通过到底可不可信」。
    3. §6 里的 P0/P1 发现 —— 别人的审计结论，不该被门禁重复发现，也不该丢掉。

    为什么要 1 和 2 分开：逐例解析器必然弱于作者手工清点（区间写法、只在
    散文里提到的用例都会漏）。所以**计数用作者的，逐例信任用我的解析，两者
    差额如实报出来** —— 拿一个偏小的解析结果冒充权威计数，是这套门禁最不该
    犯的错（它自己就是来防这个的）。

    返回 (tiers, summary, audit_findings)。
    """
    if not os.path.exists(AUDIT_MD):
        return {}, None, []
    try:
        text = open(AUDIT_MD, encoding="utf-8", errors="replace").read()
    except OSError as e:
        sys.stderr.write("读取 %s 失败：%s\n" % (AUDIT_MD, e))
        return {}, None, []

    # ── 1. 汇总计数 ──
    summary = {}
    for line in text.splitlines():
        m = RE_SUMMARY_ROW.match(line)
        if m:
            summary.setdefault(m.group(1), int(m.group(2)))

    # ── 2. 逐例分级（按章节）──
    known = set(f[:-4] + ".expected" for f in gated)
    # 单趟扫描：跟踪当前层级，同时收 token 和区间。
    #
    # ⚠ 不能把 token 和区间分两趟做。分两趟时区间要靠「回头找这段文字属于
    # 哪一层」，而 `## 5. L4` 那节也含 test_ 字样 —— 于是 test_unit01..10
    # 会被算成 L4（实测踩过：L4 报 9 个，而审计明说 L4 是 0 个可证明）。
    # 一趟扫描里层级是确定的，没有这个歧义。
    tokens, ranges, current = {}, [], None
    for line in text.splitlines():
        m = RE_TIER_SECTION.match(line)
        if m:
            current = "L" + m.group(1)
            continue
        if not current:
            continue
        for tok in RE_TOKEN.findall(line):
            tokens.setdefault(tok, current)
        for r in RE_RANGE.finditer(line):
            # ⚠ width 必须从**原始字符串**取，不能从 int 取：lo 已经是 int，
            # len(str(1)) == 1，会把 test_unit01 拼成 test_unit1，实测只匹配上
            # test_unit10_float 一个（int 侧那次「解析 63 份」就是这么错的）。
            ranges.append((r.group(1), r.group(2), r.group(3), current))

    tiers = {}
    # 区间优先（比前缀展开更具体）：test_unit01..10_* 展开成 10 个确切文件
    for head, lo_s, hi_s, tier in ranges:
        width = len(lo_s)
        for i in range(int(lo_s), int(hi_s) + 1):
            pref = "%s%0*d" % (head, width, i)
            for n in known:
                if n.startswith(pref):
                    tiers.setdefault(n, tier)
    # 精确命中
    for tok, tier in tokens.items():
        if tok + ".expected" in known:
            tiers.setdefault(tok + ".expected", tier)
    # 剩余 token 才按前缀展开 —— 这样 `test_has` 不会误吞 `test_has_scope`
    for tok, tier in tokens.items():
        if tok + ".expected" in known:
            continue
        hit = [n for n in known if n.startswith(tok)]
        if 1 <= len(hit) <= 12:
            for n in hit:
                tiers.setdefault(n, tier)

    # ── 3. §6 发现 ──
    audit_findings = [(m.group(1), m.group(2))
                      for m in (RE_AUDIT_FINDING.match(l)
                                for l in text.splitlines()) if m]
    return tiers, summary, audit_findings


# ═══════════════════════════════════════════════════════════════
# 3. 解析 run_all_expected.py --target both
# ═══════════════════════════════════════════════════════════════

RE_BUCKET = re.compile(r"^\s*(both-ok|vm-only|vm-bad|both-bad)\s+(\d+)\s*$", re.M)
# run_all_expected.py 的汇总行有两种格式并存期：
#   旧（:256）==== N cases: X both-ok / Y need attention ====
#   新（:607）==== N cases: X passed / Y failed (both/both) ====
# 2026-10-02 实测：run_all 在 18:55 改成了新格式而本正则没跟着改，于是
# **parse_run_all 恒返回 None** → ci_check 恒报 P0「找不到汇总行」→ 门禁恒 exit 2。
# 这是一条「数据源换了格式、门禁的解析器没跟上」的真实断裂（不是本次接线引入的，
# 但它会让任何「接了一根新线」的验证都无法归因，所以必须一起修）。
# 两套都接受，是为了让格式再次切换时不要又断一次。
RE_BOTH_SUM = re.compile(
    r"^====\s*(\d+)\s*cases:\s*"
    r"(?:(\d+)\s*both-ok\s*/\s*(\d+)\s*need attention"      # 旧格式
    r"|(\d+)\s*passed\s*/\s*(\d+)\s*failed)"                # 新格式
    r"(?:\s*\([^)]*\))?\s*====", re.M)
# 逐例行：`<可选缩进>`、`<可选 [FAIL] >`、用例名，后面跟 **任意条**
# `<target>/<lane>=<STATUS>`（target ∈ {vm, native}）。
#
# 格式来源（逐字抄 test/run_all_expected.py）：
#   :522  cells = " ".join("%s/%s=%s" % (t, m, result[(name,t,m)][0]) for t,m in lanes)
#   :524/:526  print("[FAIL] %-28s %s" % (name, cells))      <- 有 [FAIL] + 缩进
#   :619-620   print("    %-28s %s" % (n, ...))              <- 4 空格缩进，无 [FAIL]
# lane 条数**不写死**，由 :469-474 决定：
#   --gc=both（默认）        → vm 2 条（none + mark-sweep）；--gc=none|mark-sweep → vm 1 条
#   --native-gc=both         → native 2 条；默认 mark-sweep → native 1 条
# 状态串取值（:477）：OK / MISMATCH / PARSE-GAP / COMPILE-FAIL / NOGC-REJECT /
#   ERROR(rc=N) / TIMEOUT —— 都不含空格。
#
# 旧格式 `name vm=OK native=OK`（单段、无 lane）也仍能解析：RE_LANE_CELL 把
# 没有 `/` 的 token 当成「target 直接跟 =STATUS」，lane 记为 None。加注释
# 是为了下次格式再变时能一眼看出这里曾兼容过哪两代。
RE_CASE_LINE = re.compile(
    r"^[ \t]*(?:\[FAIL\][ \t]+)?(\S+\.eko)[ \t]+(.+?)[ \t]*$", re.M)

# 逐例行尾部的一个 lane 片段：`target/lane=STATUS`。target 必须是 vm/native
# 之一 —— 这是把逐例行与 `── 逐例 stats ──` 表（行里也有 `coll=1` 之类
# `k=v`）区分开的关键；stats 表的首个 token 是 `coll`，会被这里拒掉。
RE_LANE_CELL = re.compile(r"^([^/=]+)(?:/([^/=]+))?=(.+)$")

# --target vm 的两种输出格式（run_all_expected.py:219 与 :262）
RE_VM_FAIL = re.compile(r"^\[FAIL\]\s+(\S+\.eko)\s+\((\S+),\s*exit=(\S+)\)\s*$", re.M)
RE_VM_SUM = re.compile(r"^====\s*(\d+)\s*cases:\s*(\d+)\s*passed\s*/\s*(\d+)\s*failed",
                        re.M)


def parse_run_all_vm(stdout, expected_total):
    """解析 --target vm 的输出。

    注意 run_all_expected.py:219 的格式是 `  (STATUS, exit=rc)`，**没有
    `vm=` 前缀** —— 与 --target both 的逐例格式不同，所以要单独一套正则。
    """
    m = RE_VM_SUM.search(stdout)
    if not m:
        return None, ("run_all 输出里找不到 '==== N cases: X passed / Y failed (vm) ====' "
                      "汇总行")
    total, passed, failed = int(m.group(1)), int(m.group(2)), int(m.group(3))
    if total != expected_total:
        return None, ("run_all 跑的是 %d 例，与目录扫描得到的 %d 例不一致"
                      % (total, expected_total))
    if passed + failed != total:
        return None, ("run_all 自报 %d+%d ≠ %d，输出被截断或格式变了"
                      % (passed, failed, total))
    status = {name: (st, "未跑") for name, st, _ in RE_VM_FAIL.findall(stdout)}
    return {"total": total, "passed": passed, "failed": failed,
            "status": status, "both_ok": None, "need_attention": failed,
            "single_backend": True}, None


def _parse_case_cells(cells):
    """把逐例行尾部的 `target/lane=STATUS ...` 拆成 [(target, lane, status)]。

    返回 None 表示这**不是**逐例行（例如 `── 逐例 stats ──` 表里的
    `coll=1 alive=0 ... differential` 行）—— 判据是每个 token 的 target
    必须是 vm/native 之一。
    lane 为 None 表示旧格式的单段 `target=STATUS`（见 RE_LANE_CELL 注释）。
    """
    out = []
    for tok in cells.split():
        m = RE_LANE_CELL.match(tok)
        if not m:
            return None
        target, lane, st = m.group(1), m.group(2), m.group(3)
        if target not in ("vm", "native"):
            return None
        out.append((target, lane, st))
    return out or None


def _aggregate_target(lane_states):
    """把一个 target 的多条 lane 状态聚合成一个判据（**明确定义的规则**）：

      - 该 target 一条 lane 都没有 → "OK"（没有它失败的证据，不臆测）
      - 所有 lane 都是 "OK"        → "OK"
      - 否则                        → **按打印顺序第一条非 OK 的 lane 的状态**

    即：**vm 侧只要有一条 lane 非 OK，该例的 vm 就算不 OK；native 同理。**
    这是判据本身，不许含糊。多条非 OK 时聚合值取第一条；完整逐 lane 明细
    另存在 status_lanes 里（供 ra_code==1 的 finding 逐条说清是哪个 lane）。
    """
    if not lane_states:
        return "OK"
    for _lane, st in lane_states:
        if st != "OK":
            return st
    return "OK"


def parse_run_all(stdout, expected_total):
    """解析 --target both 的输出。

    格式来源：run_all_expected.py:246（桶计数）、:256（汇总）、
    :522-526 与 :619-620（逐例 `<target>/<lane>=<STATUS>` **任意条**）。

    **只出现非 OK 的用例**（:191-192 continue）**外加 GCDIVERGENCE 用例**
    （:520 `if not bad and name not in divergence: continue` —— divergence 即使
    所有 lane 都 OK 也会打一行）。所以两边都 OK 且无 divergence 的用例不在逐例
    列表里 —— 桶计数是它们的唯一来源。这一点在 classify 里靠 both_ok 集合补齐，
    不会把「没出现在列表里」误判成「失败」；divergence 那类会以 (OK, OK) 进
    status，再由 classify 按差分结论判成 ANOMALY。

    逐例聚合规则见 _aggregate_target：vm/native 各自「任一 lane 非 OK 即不 OK」。
    """
    buckets = {k: int(v) for k, v in RE_BUCKET.findall(stdout)}
    m = RE_BOTH_SUM.search(stdout)
    if not m:
        return None, ("run_all 输出里找不到汇总行（两种格式都试过："
                      "'==== N cases: X both-ok / Y need attention ====' 与 "
                      "'==== N cases: X passed / Y failed (both/both) ===='）"
                      "—— run_all 又改格式了，门禁的解析器没跟上")
    g = m.groups()
    total = int(g[0])
    # g[1:3] 是旧格式的 (both-ok, need attention)，g[3:5] 是新格式的 (passed, failed)。
    # 两种格式下「需要人看的例数」语义相同：旧格式直接叫 need attention，
    # 新格式叫 failed（run_all 自己按 both-bad + vm-only/both-bad 分桶汇总）。
    if g[1] is not None:
        both_ok, need_attention = int(g[1]), int(g[2])
    else:
        both_ok, need_attention = int(g[3]), int(g[4])
    if total != expected_total:
        return None, ("run_all 跑的是 %d 例，与目录扫描得到的 %d 例不一致 —— "
                      "两个数据源的用例集合对不上，结论不能合并"
                      % (total, expected_total))
    if sum(buckets.values()) != total:
        return None, ("桶计数合计 %d ≠ 总数 %d，输出被截断或格式变了"
                      % (sum(buckets.values()), total))

    status = {}
    status_lanes = {}      # name -> [(target, lane, status), ...]，原始逐 lane
    for name, cells in RE_CASE_LINE.findall(stdout):
        parsed = _parse_case_cells(cells)
        if parsed is None:
            continue                   # 不是逐例行（stats 表等）
        if name in status:
            continue                   # :522 与 :619 会对同一例重复打印
        by_target = {"vm": [], "native": []}
        for target, lane, st in parsed:
            by_target[target].append((lane, st))
        status[name] = (_aggregate_target(by_target["vm"]),
                        _aggregate_target(by_target["native"]))
        status_lanes[name] = parsed
    return {"total": total, "buckets": buckets, "status": status,
            "status_lanes": status_lanes,
            "both_ok": both_ok, "need_attention": need_attention}, None


def run_all_failure_items(ra, gated):
    """run_all exit=1 时，把非通过用例及各自的具体 lane 列出来。

    返回 [(name, ["vm/mark-sweep=MISMATCH", ...]), ...]，按用例名排序。
    与 parse_run_all 的输出形状绑定：优先用 status_lanes 的逐 lane 明细；
    --quick 的 vm-only 解析（parse_run_all_vm）没有 lane 明细，退回 status
    的聚合值 `vm=<st> native=<st>`。
    抽成独立函数是为了能被离线对照直接调用（不必整跑 11 分钟门禁）。
    """
    items = []
    for f in sorted(gated):
        lanes = ra.get("status_lanes", {}).get(f)
        if lanes is not None:
            bad = ["%s/%s=%s" % (t, (l or "?"), s)
                   for t, l, s in lanes if s != "OK"]
            if bad:
                items.append((f, bad))
            continue
        st = ra.get("status", {}).get(f)
        if st and (st[0] != "OK" or st[1] != "OK"):
            items.append((f, ["vm=%s native=%s" % (st[0], st[1])]))
    return items


# ═══════════════════════════════════════════════════════════════
# 4. 解析 diff_backends.py（两种格式：新跑解析进度行，复用解析表格行）
# ═══════════════════════════════════════════════════════════════

VERDICTS = ("一致", "分歧", "均拒绝", "不可判定")

RE_DIFF_PROGRESS = re.compile(
    r"^\s*\[\s*\d+/\s*\d+\]\s+(\S+\.eko)\s+(%s)\s+vm=([\d.]+)s\s+nat=([\d.]+)s"
    % "|".join(VERDICTS), re.M)
RE_DIFF_ROW = re.compile(
    r"^\|\s*\d+\s*\|\s*`([^`]+)`\s*\|.*\|\s*(%s)\s*\|\s*$" % "|".join(VERDICTS), re.M)
RE_DIFF_SUM = re.compile(r"合计:\s*(\d+)\s*例\s*\|\s*一致:\s*(\d+)\s*\|\s*分歧:\s*(\d+)")
RE_FP = re.compile(r"sha256:([0-9a-f]+)")

# run_all_expected.py 的指纹格式**和 diff_backends 不同**，不能复用 RE_FP。
#
# 2026-10-05 实测（`python -X utf8 test\run_all_expected.py --target vm`，
# EKO_BIN=build\dispgate\ekoc-both.exe，rc=0，stdout 22629 字节 / 239 行），
# 它锚定 exe 的两行原文是：
#     L2   'sha256 跑前 = d78913e9…f68156ff'
#     L239 '     ekoc.exe sha256 跑后 = d78913e9…f68156ff（与跑前一致，本轮结论有效）'
# 注意 `sha256` 后面**没有冒号**（RE_FP 要求 `sha256:`），只有空格和 `=`。
# 后果实测：RE_FP 对这 239 行 finditer/search **零命中** ⇒ 见
# check_run_all_fingerprint 的注释与下面的对照实验。
#
# 所以两个 runner 各配一条，不共用 —— 共用会让其中一边永远判错。
RE_FP_RUNALL = re.compile(r"^sha256\s+跑前\s*=\s*([0-9a-f]{16,})", re.M)


def parse_diff_progress(stdout, expected_n):
    """解析本进程刚跑出来的逐例进度行（diff_backends.py:322-331）。"""
    rows = {n: v for n, v in
            ((m.group(1), m.group(2)) for m in RE_DIFF_PROGRESS.finditer(stdout))}
    if expected_n is not None and len(rows) != expected_n:
        return None, ("差分输出只解析出 %d 个用例，预期 %d —— 进度行格式可能已变，"
                      "本脚本已拒绝猜测" % (len(rows), expected_n))
    m = RE_DIFF_SUM.search(stdout)
    return {"rows": rows, "summary": m.groups() if m else None,
            "source": "本次运行"}, None


def parse_diff_report(path):
    """复用已存在的报告文件：表格行（:362-376）+ 汇总行（:380-382）+ 指纹（:311）。

    复用前必须核对报告里的 ekoc 指纹与当前二进制一致 —— diff_backends 自己在
    :472 就在管这件事（并发 session 用 test/swap_ekoc.ps1 换二进制）。
    run_all_expected.py 自己也在管（:447 跑前锚定 / :639 跑后复核），只是格式
    不同：本函数用 RE_FP（`sha256:<hex>`），run_all 用 RE_FP_RUNALL
    （`sha256 跑前 = <hex>`）—— 见 RE_FP_RUNALL 上方的实测对照。
    """
    text = open(path, encoding="utf-8", errors="replace").read()
    rows = {m.group(1): m.group(2) for m in RE_DIFF_ROW.finditer(text)}
    if not rows:
        return None, "报告表格行解析不出用例 —— 表格格式可能已变"
    m = RE_DIFF_SUM.search(text)
    if m and int(m.group(1)) != len(rows):
        return None, ("报告汇总行称 %s 例，表格只解析出 %d 行 —— 报告不完整"
                      % (m.group(1), len(rows)))
    # ⚠ 报告文件里**没有** ekoc 指纹。diff_backends.py:311 把
    # `ekoc : ... (sha256:...)` 直接 write 到 stdout，而写文件的是 :480-486
    # 的 `out` 列表 —— 那行不在列表里。所以复用时拿不到强校验。
    fp = RE_FP.search(text)
    return {"rows": rows, "summary": m.groups() if m else None,
            "fp": fp.group(1) if fp else None,
            "source": "复用 %s 的报告" % time.strftime(
                "%m-%d %H:%M", time.localtime(os.path.getmtime(path))),
            "mtime": os.path.getmtime(path)}, None


# ═══════════════════════════════════════════════════════════════
# 5. 交叉归因
# ═══════════════════════════════════════════════════════════════

# 非 PASS 即算「需要人看」的分类。NOT_CORROBORATED 算进去的理由：
# 匹配了 golden 却拿不到差分结论，等于这条通过没被第二根轴验证过。
BAD_CLASSES = ("FORK", "BOTH_WRONG_SAME", "BOTH_WRONG_DIFF",
               "ANOMALY", "CANNOT_TELL", "NOT_CORROBORATED")

NOT_BUILT = ("PARSE-GAP", "COMPILE-FAIL")


def classify_case(name, vm, nat, verdict):
    """三信号 → 一个类别。理由写在 CATEGORY_NOTE 里供报告引用。"""
    vm_ok, nat_ok = vm == "OK", nat == "OK"
    if vm_ok and nat_ok:
        if verdict == "一致":
            return "PASS"
        if verdict == "分歧":
            # 两边都逐行等于同一个 golden，却判「不一致」——逻辑上不可能，
            # 除非两个 runner 的归一化口径不同（已实测确认，见 P1-2）。
            return "ANOMALY"
        return "NOT_CORROBORATED"
    if vm_ok != nat_ok:
        return "FORK"
    if verdict == "一致":
        return "BOTH_WRONG_SAME"
    if verdict == "分歧":
        return "BOTH_WRONG_DIFF"
    return "CANNOT_TELL"


CATEGORY_NOTE = {
    "PASS": "两侧都匹配 golden，且两端输出逐行相同 —— 唯一可信的通过",
    "FORK": "只有一侧匹配 golden —— 一侧对一侧错。golden 抓到了，是好结果",
    "BOTH_WRONG_SAME": "**两侧都不匹配 golden，但两端输出相同** —— 共享同一个误解。"
                       "差分工具结构上抓不到这一类（它只比两端），"
                       "只有 golden 能抓，而 golden 也可能一起错。需人工判断",
    "BOTH_WRONG_DIFF": "两侧都不匹配 golden，且两端输出不同 —— 需人工判断",
    "ANOMALY": "**两侧都匹配 golden，差分却判「分歧」** —— 两个 runner 的归一化"
               "口径不一致（框架不自洽），不是实现问题",
    "CANNOT_TELL": "至少一侧没跑起来，或两侧均拒绝 —— 比对无意义，不算通过",
    "NOT_CORROBORATED": "匹配了 golden，但不在差分工具的用例范围内 —— "
                        "这条通过只被一根轴验证过",
}


# ═══════════════════════════════════════════════════════════════
# 6. 跑外部脚本
# ═══════════════════════════════════════════════════════════════

def run_script(script, extra_args, timeout, label):
    # `-X utf8` 不是锦上添花，是**必需**：子进程拿到的是管道 stdout，
    # 此时 Python 用控制台 ANSI 代码页（这里 936）编码，于是 run_all_expected.py
    # 在 :549 打印一个 `⇒` 时抛 UnicodeEncodeError **中途死掉** —— 它的
    # 「==== N cases ... ====」汇总行根本没机会打出来。
    # 实测（本轮，双向对照，MUTATION LANDED=True）：
    #   带 -X utf8 → exit 0，stdout 1893 B，汇总行可见
    #   不带        → exit 1，stdout  382 B，UnicodeEncodeError
    # 后果非常严重且**长期被忽略**：parse_run_all 拿到 382 字节残缺输出 →
    # 恒返回 None → 门禁恒报 P0「找不到汇总行」→ **门禁恒 exit 2**。
    # 换句话说在这根线修好之前，本门禁的 VM/native 数字**全部无效**。
    cmd = [sys.executable, "-X", "utf8", script] + extra_args
    t0 = time.time()
    p = subprocess.run(cmd, capture_output=True, timeout=timeout)
    out = p.stdout.decode("utf-8", "replace")
    print("  · %-22s exit=%s  用时 %.1fs" % (label, p.returncode, time.time() - t0))
    if p.returncode != 0 and "UnicodeEncodeError" in p.stderr.decode("utf-8", "replace"):
        print("  · %-22s ⚠ 子进程因 stdout 编码崩了（缺 -X utf8？）" % label)
    return p.returncode, out, p.stderr.decode("utf-8", "replace")


# ═══════════════════════════════════════════════════════════════════
# 6b. .expected 哈希清单校验（防线 2 / E16）
# ═══════════════════════════════════════════════════════════════════
#
# 为什么它必须挂在这里，而不是留在「谁记得跑谁跑」的状态
# ---------------------------------------------------------
# `verify_expected_manifest.py` 自 2026-10-01 起就存在，但**全仓零执行调用点**：
# grep `manifest` / `gate_all` / `verify_` 在本文件里 0 命中，`run_gate_all.py`
# 的 `REQUIRED_GATES` 也不含它。于是它的 exit 2 一直挂着却没人跑 ——
# **这比不接线更坏**：它给人「有防线」的错觉，而实际效果是 0。
#
# 挂进来的代价是明摆着的：本门禁从今天起会**因为清单不自洽而恒定 exit 2**
# （当前 22 条 P0）。这是**正确状态**，不是回归 —— 那 17 条未登记基线
# 是并发线新产出、尚未审的，「还没人审」这个标记必须保持显眼。
# 想让它变绿，正确做法是逐条走 `--amend` / `--update` 留痕，不是绕过本检查。
#
# `--no-manifest-gate` 只为**证伪实验**存在（见 doc/b04-E7-*.md）：
# 用来证明「拆掉这根线之后 exit 0 立刻回来」，即这根线确实是拦它的。
# 日常使用不要加。

_RE_MANIFEST_P0 = re.compile(r"^\s*\[P0\]\s*(.+?)\s*$")
# P1 也要搬（2026-10-02 补）。原来只抄 [P0]，规则是「不偷偷降级别人定的级」——
# 但那条规则有个漏洞：**把别人报的 P1 直接丢了**，等于让清单校验器的一部分
# 结论在门禁里凭空消失。实测踩到：`--reproduce-all` 把 test_goroutine 判成
# 「基线不稳定」并发了 [P1]，而门禁的 findings 里一条都没有，只在
# build/agent-ci/expected_manifest_report.txt 里躺着 —— 看门禁报告的人
# 根本不会去翻那个文件，于是「有一个基线是不稳定的」这件事等于没报。
#
# 现在两条规则合起来是完整的：**不降级 P0，也不静默丢弃 P1**。
_RE_MANIFEST_P1 = re.compile(r"^\s*\[P1\]\s*(.+?)\s*$")
# 「复现结果: 88 / 89 逐字节复现」—— 把分子分母都带上来，因为「有没有跑」
# 和「跑了几个」是两件事，后者才是「这次到底测了多少」的诚实口径。
_RE_REPRO = re.compile(r"^复现结果:\s*(\d+\s*/\s*\d+\s*逐字节复现.*)$")
# 头部计数行：键后面允许跟一句解释（例如「未登记（磁盘有清单无）: 17」），
# 所以正则不能要求键与冒号紧邻 —— 否则「未登记」这类计数会被整条漏掉，
# 报告上就只剩「不一致=4」，看上去比实际干净。
_RE_MANIFEST_HEAD = re.compile(
    r"^(哈希比对|不一致|未登记|僵尸条目|孤儿基线|清单条目不变量被破坏)"
    r"[^:：]*[:：]\s*(.+?)\s*$")


def check_expected_manifest(say, disabled=False, reproduce=True):
    """跑 `verify_expected_manifest.py`，把它的 P0 原样搬进本门禁的 findings。

    返回 (findings, detail_dict)。detail_dict 供 --json 输出。

    设计上刻意**不重新实现**任何校验：清单口径（哪些文件算、哈希怎么归一、
    能不能复现）只在 verify_expected_manifest.py 里有一份。这里只做三件事：
      1. 跑它；
      2. 把它的 [P0] 和 [P1] 行**按原等级**抄成 findings —— 两条规则合起来是
         「既不偷偷降级别人定的 P0，也不静默丢弃别人报的 P1」。第一版只抄 P0，
         结果校验器的一半结论在门禁报告里凭空消失（实测踩到，见 _RE_MANIFEST_P1）；
      3. 它自己崩了 / 输出解析不了 → P0（查不了 ≠ 通过）。

    `reproduce` 会额外带上 `--reproduce-all`：用基线 exe 把每一份**已登记**基线
    实跑一遍（两个 GC 模式），逐字节对比。这才是「基线还成不成立」的硬判据 ——
    清单哈希只能证明「.expected 没被改过」，证明不了「.expected 还对得上现在的
    源码产出的东西」。缺了它，「MATCH」有可能只是没人重跑过。

    实测代价：89 份基线 × 2 个 GC 模式 = 178 次 VM 调用，**9 秒**。
    便宜到这个程度就没有理由不默认开 —— 一个 9 秒的硬判据被留在 opt-in 里，
    等于下一任接手的人不会开它。
    """
    if disabled:
        say("哈希清单校验:          **已按 --no-manifest-gate 跳过**")
        return [], {"skipped": True}
    if not os.path.exists(MANIFEST_CHK):
        msg = ("**清单校验器缺席**（%s）—— 防线 2 无从执行。"
               "「防线在位」这件事本身无法被检验" % disp_rel(MANIFEST_CHK))
        say("哈希清单校验:          %s" % msg)
        return [("P0", msg)], {"missing": True}

    t0 = time.time()
    # 显式传 EKO_BIN：清单校验器的复现闸要用固定基线 exe，不能让它自己挑一个。
    env = dict(os.environ)
    env.setdefault("EKO_BIN", find_ekoc())
    # --out 写权威副本到 build/agent-ci/，stdout 只留摘要（避免整屏刷屏）。
    rep = os.path.join(CI_ART, "expected_manifest_report.txt")
    mcmd = [sys.executable, "-X", "utf8", MANIFEST_CHK, "--out", rep]
    if reproduce:
        mcmd.append("--reproduce-all")
    try:
        p = subprocess.run(mcmd, capture_output=True, env=env, cwd=ROOT, timeout=3600)
    except subprocess.TimeoutExpired:
        msg = ("清单校验器跑满 3600s 未返回 —— 无法判定清单是否自洽，"
               "**查不了 ≠ 通过**")
        say("哈希清单校验:          %s" % msg)
        return [("P0", msg)], {"timeout": True}
    out = p.stdout.decode("utf-8", "replace")

    detail = {"exit": p.returncode, "report": disp_rel(rep)}
    if p.returncode not in (0, 2):
        err = p.stderr.decode("utf-8", "replace").strip()[:400]
        msg = ("清单校验器返回 %d（它只该返回 0 或 2）—— 它自己崩了，"
               "防线 2 当前**不在位**，而崩掉不等于拦住" % p.returncode)
        if err:
            msg += "  stderr: %s" % err
        say("哈希清单校验:          %s" % msg)
        detail["crashed"] = True
        return [("P0", msg)], detail

    # 摘头部计数 + 复现结论 + 抄 [P0]/[P1] 行
    p0 = []
    p1 = []
    stats = {}
    repro = None
    for line in out.splitlines():
        m = _RE_MANIFEST_HEAD.match(line)
        if m:
            stats[m.group(1)] = m.group(2)
            continue
        m = _RE_REPRO.match(line)
        if m:
            repro = m.group(1).strip()
            continue
        m = _RE_MANIFEST_P0.match(line)
        if m:
            body = m.group(1)
            if body.startswith("明细 "):     # 明细行与上面那条重复，不重复报
                continue
            p0.append(body)
            continue
        m = _RE_MANIFEST_P1.match(line)
        if m:
            p1.append(m.group(1))

    parts = ["exit=%d" % p.returncode]
    parts += ["%s=%s" % (k, v) for k, v in stats.items()
              if k in ("不一致", "未登记", "僵尸条目", "孤儿基线",
                       "清单条目不变量被破坏")]
    if repro:
        parts.append("复现 " + repro)
    say("哈希清单校验:          %s" % "  ".join(parts))
    if p0:
        say("                       ⚠ %d 条 P0（详见 %s）—— 清单不自洽，"
            "本门禁因此 exit 2" % (len(p0), disp_rel(rep)))
        say("                       这些是**待审基线**（未登记 / 哈希与清单不符），"
            "不是回归。想变绿请逐条走 --amend / --update 留痕。")
    if p1:
        say("                       ⚠ %d 条 P1（详见 %s）—— 已一并搬进本门禁的"
            "框架层问题清单（等级不变）" % (len(p1), disp_rel(rep)))
    detail["p0_count"] = len(p0)
    detail["p1_count"] = len(p1)
    detail["stats"] = stats
    detail["reproduce"] = repro
    detail["p0"] = p0
    detail["p1"] = p1
    return ([("P0", "清单校验: %s" % b) for b in p0] +
            [("P1", "清单校验: %s" % b) for b in p1]), detail


# ═══════════════════════════════════════════════════════════════════
# 6c. 陈旧基线检测（mtime）—— 2026-10-05 新增，默认开、纯读
# ═══════════════════════════════════════════════════════════════════
#
# 为什么需要它（这是既有防线共同留下的一个「静默的洞」）
# ---------------------------------------------------------
# 既有的两条基线防线**都不看 mtime**：
#   · verify_expected_manifest.py 的清单哈希只证明「.expected 没被改过」，
#     证明不了「.eko 被改过而 .expected 没跟着重新生成」—— 哈希不变，
#     所以它一字不报。
#   · `--reproduce-all` 用**当前**源码/基线复现，问的是「这份基线跑不跑得
#     出来」。.eko 改了、基线却没重生成时，只要新 .eko 的输出恰好仍能被
#     旧基线以外的判据接受（或 baseline exe 与源码本就同步），它照样绿。
# 于是「改了 .eko、忘了重生成 .expected」这一类可以**无声通过**，而且会
# 悄悄累积。实测本仓 2026-10-05：119 个同名配对里 22 个 .expected 比 .eko
# 旧（台账 10-03 记的是 11 个 —— 两天里翻了一倍，正是它能悄悄翻倍的证据）。
#
# 为什么只查**已登记**的配对（硬约束，不是省事）
# ---------------------------------------------------------
# 那 22 个陈旧里，15 个已在 .expected-manifest.json 里登记、7 个未登记。
# 未登记的 7 个**已经**被 verify_expected_manifest.py 判成 P0「未登记基线」
# —— 它们不是「静默」的。真正会穿过所有既有防线的是那 15 个：哈希一致、
# 复现 102/102、门禁一字不报。所以本检查的范围 = **已登记配对**，绝不把
# 未登记的那 7 个算进新类（那会与「未登记=17」这个数重复计数）。
# `all_stale` 仍然把 22 个全数列出来供报告展示，只是 findings 只取已登记的
# 那些 —— 可见性不丢，计数口径不动。
#
# 阈值：1 秒（镜像 verify_expected_manifest.MTIME_TOLERANCE_S）
# ---------------------------------------------------------
# 同一秒内写盘的两个文件，st_mtime 可能差几十微秒（NTFS / ext4 时间戳精度），
# 那不是「.expected 陈旧」。所以容忍 1 秒。放大会把「刚重新生成过、又顺手
# 改了 .eko」的边缘情况排除掉（实测 0.3 分钟档就少了 nogc_scope_loop_reuse
# 一条）；本检查取 1 秒是为了**不靠调阈值把数字调好看**，而不是为了多报。
#
# ⚠ 已知局限（必须配着读，否则会误用）
# ---------------------------------------------------------
#   · **git 不保存 mtime。全新 clone / checkout 会把所有文件 mtime 重置为
#     检出时刻**，于是本节在全新 clone 里大概报 0 条。**它是工作树卫生检查，
#     不是「基线正确性检查」**：能抓「改了 .eko 没重新生成 .expected」，
#     抓不到「基线内容本身是错的」（后者是 --reproduce-all + 人审的账）。
#   · 一次批量拷贝 / 批量 touch 会让成片文件同时变旧 → 成片假阳性。
#     本仓实测 test_unit01..10 那 10 条就是这种批量痕迹（落后 4367.9 分钟，
#     同一时刻），所以它们是「值得先看」而不是「一定是错的」。
#   · 本检查**只做 stat**，不读任何 golden 内容、不写任何文件（纯读）。

STALE_TOLERANCE_S = 1.0


def load_registered_expected():
    """读 .expected-manifest.json，返回已登记 .expected 名字集合。

    读不出来（缺失 / 坏 JSON / 结构不对）返回 None —— 调用方据此报「查不了」，
    绝不把「不知道哪些已登记」当成「没有已登记的」静默放过。
    """
    if not os.path.exists(MANIFEST_JSON):
        return None
    try:
        with open(MANIFEST_JSON, "r", encoding="utf-8") as f:
            man = json.load(f)
    except (OSError, ValueError):
        return None
    files = man.get("files")
    if not isinstance(files, dict):
        return None
    return set(files.keys())


def scan_stale_golden(registered):
    """纯 stat 扫描：返回 (陈旧列表, 同名配对总数)。

    陈旧列表 = [(.expected 名, 落后秒数, 是否已登记)]，按落后降序。
    同名配对总数 = test/ 顶层既有同名 .eko 又有 .expected 的配对数（分母），
    与「已登记数」不是一回事——已登记 102 < 同名配对 119。

    与 verify_expected_manifest.py 的 scan_stale() 同一口径（非递归扫 test/
    顶层的 .expected，只看有同名 .eko 的配对）。区别仅在于本函数**多带一个
    「是否已登记」标记**，供调用方决定谁进 findings（硬约束：未登记的归 P0）。

    只调用 os.path.getmtime / os.path.exists，绝不打开文件。
    """
    all_stale = []
    eligible = 0
    if not os.path.isdir(TESTDIR):
        return all_stale, eligible
    for name in sorted(os.listdir(TESTDIR)):
        if not name.endswith(".expected"):
            continue
        eko = os.path.join(TESTDIR, name[:-len(".expected")] + ".eko")
        exp = os.path.join(TESTDIR, name)
        if not os.path.exists(eko) or not os.path.exists(exp):
            continue
        eligible += 1
        lag = os.path.getmtime(eko) - os.path.getmtime(exp)
        if lag > STALE_TOLERANCE_S:
            all_stale.append((name, lag, name in (registered or set())))
    all_stale.sort(key=lambda t: -t[1])
    return all_stale, eligible


def check_stale_golden(say):
    """默认开的陈旧基线检查。返回 (findings, detail)。

    findings 只覆盖**已登记**的陈旧配对（未登记的已由「未登记」P0 覆盖，
    不重复计）。detail 供 --json，并带全部同名陈旧配对（含未登记）供报告展示。
    """
    registered = load_registered_expected()
    if registered is None:
        msg = ("**陈旧基线检查无法判定** —— 读不出 %s 的已登记名单，"
               "无法区分「已登记」与「未登记」。查不了 ≠ 通过"
               % disp_rel(MANIFEST_JSON))
        say("陈旧基线检测:          %s" % msg)
        return [("P1", "陈旧基线: %s" % msg)], {"unavailable": True}
    all_stale, eligible = scan_stale_golden(registered)
    reg_stale = [t for t in all_stale if t[2]]
    unreg_stale = [t for t in all_stale if not t[2]]

    say("陈旧基线检测:          %d 条陈旧（已登记 %d/%d、未登记 %d/%d；"
        "同名配对共 %d 对，已登记 %d < 配对 %d）"
        % (len(all_stale), len(reg_stale), len(registered),
           len(unreg_stale), eligible - len(registered),
           eligible, len(registered), eligible))
    if reg_stale:
        say("                       ⚠ 工作树卫生信号（git 不保存 mtime："
            "全新 clone 会报 0；批量拷贝会成片假阳）。")
        for name, lag, _ in reg_stale:
            say("                         · %-38s 落后 %9.1f 分钟" % (name, lag / 60.0))
    detail = {
        "registered_total": len(registered),
        "eligible_pairs": eligible,
        "eligible_registered": len(registered),
        "stale_registered": [[n, round(l / 60.0, 1)] for n, l, _ in reg_stale],
        "stale_all": [[n, round(l / 60.0, 1), r] for n, l, r in all_stale],
        "tolerance_s": STALE_TOLERANCE_S,
    }
    findings = [
        ("P1",
         "陈旧基线：%s 的 .expected 比同名 .eko 旧 %.1f 分钟 —— 改了 .eko 却"
         "没重新生成基线时，哈希清单与复现闸都不会响。mtime 是**工作树卫生**"
         "信号（git 不保存 mtime，全新 clone 报 0；批量拷贝会成片假阳），"
         "硬判据见 --reproduce-all" % (name, lag / 60.0))
        for name, lag, _ in reg_stale]
    return findings, detail


def check_run_all_fingerprint(run_all_stdout, expect_fp=None):
    """run_all_expected.py **报** ekoc 指纹，但本脚本原来读不出来（2026-10-05 修好）。

    ── 这里原来有一条**判断依据已过期**的 P1 ────────────────────────────
    原文（本函数旧 docstring + :519-521 注释）断言：
        「run_all_expected.py **没有**这个检查」/「实测：搜 sha256/hashlib/
         fingerprint 零命中」
    那个「实测」是错的，而且错的**方向**和直觉相反：
      · run_all_expected.py:447/449/639/647 一直在算并打印 exe 的 sha256
        （跑前锚定 + 跑后复核），2026-10-05 实测输出里三行都在（见 RE_FP_RUNALL
        上方引的原文）。
      · 本脚本当时**匹配不到**它 —— 用的 RE_FP 要求 `sha256:<hex>`，而 run_all
        印的是 `sha256 跑前 = <hex>`（空格 + `=`，无冒号）。
      · 关键的方向问题：`if RE_FP.search(...): return []` ⇒ **匹配到 = 不报**。
        所以「匹配不到」的后果不是「死代码、从不触发」，而是**每一次都报**。
        实测对照（喂真实 stdout）：RE_FP 零命中 → 返回 1 条 P1。
        也就是说这条 P1 一直在制造噪声，而它自己给的理由是假的。
      · ⇒ 所以**不能删**：删了就再没有任何东西能发现「run_all 不锚定 exe」
        （那是并发线用 swap_ekoc.ps1 换二进制时的真实盲区）。要**修好判据**。

    ── 修好之后它做什么（两档，都保留 fail-closed）──────────────────────
      1. stdout 里解不出指纹 → P1：run_all 没锚定它测的 exe，无法确认数字跑在
         哪个二进制上（这才是这条 P1 原本要抓的东西）。
      2. 解出来了、且传了 `expect_fp`（本脚本自己算的当前 ekoc 指纹）但两者不
         等 → P1：**数字跑在另一个二进制上**。原实现只判「有没有」，判不出
         「是哪一个」；第 2 档把它补齐，这也是这条 P1 真正的目的。
      `expect_fp=None` 时退化成原来的「只判有没有」，签名对旧调用点兼容。
    """
    m = RE_FP_RUNALL.search(run_all_stdout or "")
    if not m:
        return [("P1", "**从 run_all_expected.py 的输出里解不出 ekoc 指纹**（该脚本"
                       "本该在 :447/:449 锚定、:639/:647 复核 exe 的 sha256，但输出里"
                       "没有可识别的指纹行）—— 无法确认 VM/native 数字跑在哪个二进制"
                       "上。若本轮期间有人换过 ekoc，交叉归因失效。判据：RE_FP_RUNALL"
                       "（`^sha256 跑前 = <hex>`）；若 run_all 改了这条格式，本项会"
                       "开始报警，那是**故意的**（宁可误报也不静默放行）")]
    got = m.group(1)
    # ⚠ 长度不同，必须按**共同前缀**比，不能直接 `got != expect_fp`：
    #   本脚本的 fingerprint() 只返回前 12 位（:140-144），run_all 印的是完整 64 位。
    #   直接比会永远不等 ⇒ 每次都误报「被换过」。踩过一次：实测
    #   got='d78913e975ef66ef…'(64) vs expect_fp='26aca819feee'(12)。
    # 取 min(len) 位比较：12 位 sha256 前缀在本仓规模下足够区分不同产物。
    if expect_fp:
        n = min(len(got), len(expect_fp))
        if got[:n].lower() != expect_fp[:n].lower():
            return [("P1", "**run_all_expected.py 报的 ekoc 指纹 %s 与当前 ekoc %s "
                           "不一致** —— VM/native 数字跑在另一个二进制上（典型成因："
                           "本轮期间有人换了 ekoc，或 EKO_BIN 传下去的和本脚本算的"
                           "不是同一个文件）。交叉归因失效。根治：换回同一个二进制后"
                           "重跑，或用 $env:EKO_BIN 显式钉死"
                           % (got[:12], expect_fp[:12]))]
    return []


# ═══════════════════════════════════════════════════════════════
# 7. 主流程
# ═══════════════════════════════════════════════════════════════

def main():
    ap = argparse.ArgumentParser(
        description="ekolang CI 门禁：VM / native / 差分 / 静默跳过 / golden 可信度，"
                    "合成一个可信数字。0=全绿 1=有失败 2=框架层问题")
    ap.add_argument("--quick", action="store_true",
                    help="只跑 VM（native 与差分标为「未运行」，不做完整门禁）")
    ap.add_argument("--strict", action="store_true",
                    help="把 P1 框架问题也升级为 exit 2")
    ap.add_argument("--only", help="只跑文件名含该子串的用例（转交两个 runner）")
    ap.add_argument("--no-reuse-diff", action="store_true",
                    help="强制重跑 diff_backends，不复用旧报告")
    ap.add_argument("--json", action="store_true", help="额外产出机器可读结果")
    ap.add_argument("--no-manifest-gate", action="store_true",
                    help="【仅证伪用】跳过 .expected 哈希清单校验。日常使用不要加："
                         "该开关存在的唯一目的是让 doc/b04-E7 里的对照组能证明"
                         "「拆掉这根线 exit 0 就回来」，从而证明这根线确实在拦")
    ap.add_argument("--no-reproduce-all", action="store_true",
                    help="清单校验时跳过「全量基线复现」（省 ~9s + 2N 次 VM 调用）。"
                         "代价是少掉唯一一条不看 mtime 的硬判据 —— "
                         "清单哈希只能证明 .expected 没被改过，证明不了它还对得上"
                         "现在的源码产出")
    ap.add_argument("--out", default=os.path.join(CI_ART, "ci_check_report.txt"),
                    help="权威报告副本写到哪里（默认 build\\agent-ci\\）")
    args = ap.parse_args()

    findings = []      # 框架层问题：(等级, 说明)
    out_lines = []

    def say(s=""):
        out_lines.append(s)

    ekoc = find_ekoc()

    # ── 前置检查 ──
    say("=" * 78)
    say("ekolang CI 门禁")
    say("=" * 78)
    if not os.path.exists(ekoc):
        say("FATAL: 找不到编译器 %s" % ekoc)
        say("本门禁无法产生任何数据。先构建 ekoc.exe。")
        _emit(out_lines, args)
        return 2
    fp = fingerprint(ekoc)
    say("ekoc        : %s" % disp_rel(ekoc))
    say("             sha256:%s   %d 字节" % (fp, os.path.getsize(ekoc)))

    # ── 新鲜度门禁（2026-10-01）──
    # 上面这个 sha256 只说明「跑的是哪个二进制」，不说明「那个二进制对应哪份
    # 源码」。实测踩到过一次：ekoc.exe 停在 09-30 23:00:58，之后 6 个源文件
    # 被改（BytecodeFile/Compiler/SemanticAnalyzer/Interpreter/EscapeSummary/
    # GcOptions），而 run_all_expected.py 照样报 74/74 —— 绿得毫无证明力。
    # 下面每一行数字都建立在「二进制 == 当前源码」这个前提上，前提不成立时
    # 整份报告都不成立，所以这是 P0 而不是 P1。
    if _freshness is None:
        _st, _pl = "unknown", {"reason": "check_build_freshness.py 找不到或导入失败"}
    else:
        try:
            _st, _pl = _freshness.check(ekoc)
        except Exception as _e:
            _st, _pl = "unknown", {"reason": "新鲜度检查抛异常: %r" % (_e,)}
    if _st == "stale":
        say("源码新鲜度  : **陈旧** —— 以下所有数字都不代表当前源码")
        for _f in _pl["stale_files"]:
            say("             比 exe 新: %s" % _f["path"])
        findings.append(("P0", "**ekoc 比 %d 个源文件旧** —— 本轮全部测试数据"
                        "证明的是旧代码。先 build.bat 重编再跑。见 tools/"
                        "check_build_freshness.py" % _pl["stale_count"]))
    elif _st == "unknown":
        say("源码新鲜度  : 查不了（%s）" % _pl.get("reason", "?"))
        findings.append(("P0", "**无法判定 ekoc 的新鲜度**（%s）—— 门禁查不了"
                        "不等于通过" % _pl.get("reason", "?")))
    else:
        say("源码新鲜度  : 新鲜（比所有 %d 个源文件都新）"
            % _pl.get("source_count", 0))

    # ── 防线 2 / E16：.expected 哈希清单校验 ──
    # 位置在「用例发现」之前：本门禁后面所有的数字都建立在「基线没被洗过」
    # 这个前提上，清单不自洽时那些数字没有意义。
    man_findings, man_detail = check_expected_manifest(say, args.no_manifest_gate,
                                                     reproduce=not args.no_reproduce_all)
    findings.extend(man_findings)

    missing = [p for p in (RUN_ALL, DIFF_BK) if not os.path.exists(p)]
    if missing:
        say("FATAL: 缺少数据源脚本：%s" % ", ".join(missing))
        _emit(out_lines, args)
        return 2

    # ── 用例发现（与 run_all:149-150 同口径）──
    all_eko, gated_all, no_golden, orphan = discover()
    # 有基线但不在差分范围内 = run_all 会跑、差分永远不跑。这是个真实的
    # 覆盖缝隙 —— 但 2026-11-21 起 diff_backends.py 已改成**覆盖所有带
    # .expected 的用例**（不再只认 test_ 前缀），所以这个集合为空。
    gated_not_differed = []
    # 差分的范围 = **所有** test_ 前缀的 .eko，**不要求**同名 .expected ——
    # 这正是 diff_backends.py:290-291 的枚举口径（它不需要 golden）。
    # ⚠ 此处曾误写成 `[f for f in gated_all if f.startswith("test_")]`，等于
    # 额外套了「必须有基线」这个 diff_backends 根本没有的条件，把 12 个
    # 「仅差分有覆盖、无基线」的用例排除在外，预期值因此少算 12（95→83），
    # 触发 parse_diff_progress 的「解析数 ≠ 预期数」误报 P0。
    diff_scope_all = list(gated_all)   # 与 diff_backends 的新口径一致：所有带基线的用例
    # 本轮实际参与归因的集合（--only 会缩小它）。所有「逐例」结论都只覆盖
    # gated_scope —— 集合外的用例绝不会被算成通过，也不会算成失败。
    gated = [f for f in gated_all if (not args.only or args.only in f)]
    diff_scope = [f for f in diff_scope_all if (not args.only or args.only in f)]
    say("用例发现    : test/ 下 .eko 共 %d 个" % len(all_eko))
    say("             有基线（run_all 的范围）%d 个" % len(gated_all))
    say("             差分范围（所有带基线用例）%d 个" % len(diff_scope_all))
    say("             本轮归因范围: %d 个%s" % (len(gated),
                                            "" if not args.only else "（--only 过滤）"))
    say("")

    # ── 6c. 陈旧基线（默认开；纯 stat，不碰任何 golden 内容）──
    stale_findings, stale_detail = check_stale_golden(say)
    findings.extend(stale_findings)
    say("")

    say("跑数据源（native 每例含一次 g++，请耐心）...")
    # 数据源起点也记一下：目录在这轮里若被改动，「用例发现」的计数就只是
    # 某一瞬间的快照。并发 session 正在加测试文件，这不罕见。
    snap = time.time()
    run_all_dir_sig = _dir_signature(TESTDIR)
    # ── run_all_expected.py ──
    # --quick 只跑 VM：--target vm 实测约 0.03s/例，72 例约 2s；
    # --target both 要给每个用例编一次 C++，实测约 3.4s/例，72 例约 4min。
    # 两者差 120 倍，所以这个开关必须是真开关，不能只是「少打点字」。
    ra_target = "vm" if args.quick else "both"
    ra_args = ["--target", ra_target] + (["--only", args.only] if args.only else [])
    ra_code, ra_out, ra_err = run_script(RUN_ALL, ra_args, timeout=3600,
                                         label="run_all (%s)" % ra_target)
    native_axis_unverified = None
    if ra_code == 2:
        # exit 2 有**四个**成因（run_all_expected.py:438/442/644 + ekoc-stale），
        # 不能一律写成「找不到 ekoc」。2026-10-02 实测：本机 g++ 不在 PATH，命中 :442，
        # 而 ekoc.exe 一直好好的（:722 的存在性检查刚刚通过）—— 同一轮里
        # 「ekoc 存在」和「找不到 ekoc」同时出现，就是归因错的现场证据。
        #
        # 分级用门禁自己的定义（:736-737：前提不成立时整份报告都不成立
        # ⇒ P0 = 被测对象坏了 / 数字不描述它自称的东西）：
        #   ekoc-unusable / ekoc-replaced → P0：仓库产物坏了，数字全无效
        #   ekoc-stale                   → P0：**产物能跑，但跑的不是当前源码**。
        #                                   与上面两个同级（报告里那个新鲜度门禁
        #                                   就是同一件事，只是晚了几百行才报）。
        #   toolchain-missing            → P2：**本机**缺工具链，native 轴
        #                                    「未验证」。VM 轴数字仍然成立。
        # 匹配不到就报 unknown=P0，绝不猜 —— 猜一个像样的原因比说不知道更坏。
        # **未知码不降级也不放行**：它仍走下面的 unknown 分支拿 P0，fail-closed 不变。
        reason = ""
        for line in (ra_err or "").splitlines():
            if line.startswith("EKOGATE_REASON="):
                reason = line.split("=", 1)[1].strip()
                break
        if reason == "toolchain-missing":
            native_axis_unverified = "toolchain-missing"
            findings.append((
                "P2",
                "native 轴**未验证**（本机 g++ 不在 PATH）—— 这**不是**"
                "「验证过并且不通过」，native 一根轴本轮没有数据。"
                "ekoc.exe 本身是好的，VM 轴数字仍然有效。两条出路："
                "(1) 把 C:\\Environment\\cpp\\mingw64\\bin 加进 PATH；"
                "(2) 只想验 VM 轴就加 --quick（实测 --target vm rc=0、106/106）"))
            say("  · run_all 返回 2：**native 轴未验证**（工具链缺失，非产品缺陷）")
            say("  · 下一步：加 PATH 或用 --quick；不要去查 ekoc，它没坏")
        elif reason == "ekoc-stale":
            # P0。理由必须写足，因为它最容易被当成「跑挂了、重跑一次就好」：
            # 它不是 flaky，是**被测对象不是当前源码**。重跑同一个二进制跑的还是
            # 同一份旧代码，同样的 119/119、同样的逐例 PASS —— 那些数字不描述当前
            # 源码 ⇒ 整轮结论作废。与 ekoc-unusable / ekoc-replaced 同级：
            # 三者都是「前提不成立」，不是「某一条用例没过」。
            findings.append((
                "P0",
                "run_all_expected.py 返回 2（ekoc-stale）—— **被测的 ekoc 产物比当前"
                "源码旧**。这不是「跑挂了、重跑一次就好」：重跑同一个二进制，跑的还是"
                "同一份旧代码，出来的通过数与逐例 PASS 全部**不描述当前源码**，整轮"
                "结论作废（与 ekoc-unusable / ekoc-replaced 同级：前提不成立时数字没有"
                "意义）。可行动信息：(1) 本轮被测的二进制路径与 sha256 见下方 run_all "
                "的原始输出；(2) 比 exe 新的源文件清单见本报告「源码新鲜度」一段，"
                "它调 tools\\check_build_freshness.py 逐个列出；(3) 重建：跑 build.bat "
                "（或 build.ps1）重编 ekoc.exe 后重跑本门禁 —— 在重建之前，本轮任何"
                "数字都不要引用"))
            say("  · run_all 返回 2（ekoc-stale）：**被测产物比源码旧** ⇒ 本轮全部数字"
                "不描述当前源码，整轮结论作废")
            say("  · 下一步：build.bat 重建 ekoc.exe 后重跑；陈旧文件清单见下方"
                "「源码新鲜度」段与 run_all 的原始 stderr")
        elif reason in ("ekoc-unusable", "ekoc-replaced"):
            findings.append(("P0", "run_all_expected.py 返回 2（%s）—— "
                                   "**被测的 ekoc 产物不可用**，本轮 VM/native "
                                   "数字全部无效" % reason))
            say("  · run_all 返回 2（%s），本轮无效" % reason)
        else:
            # 保持既有语义：没有成因码 / 不认识的成因码 = P0 + fail-closed，不猜。
            findings.append(("P0", "run_all_expected.py 返回 2 但**没给出成因码**"
                                   "（EKOGATE_REASON 未见，或本脚本不认识的码 %r）"
                                   "—— 无法归因，本轮数字全部无效。下面是它的原始 "
                                   "stderr" % (reason or None,)))
            say("  · run_all 返回 2，成因未知（EKOGATE_REASON=%r）"
                % (reason or ""))
        # 原先截断到 300 字符，实测恰好把唯一那条出路 `--target vm` 砍掉了
        #（stderr 465 → 300，少 165 字符）。归因信息不该被截断。
        say((ra_err or "").strip()[:1200])
    ra, ra_err2 = (None, None)
    if ra_code != 2:
        parser = parse_run_all_vm if args.quick else parse_run_all
        ra, ra_err2 = parser(ra_out, len(gated))
        if ra_err2:
            findings.append(("P0", "run_all 输出解析失败：%s" % ra_err2))

    # ── run_all exit=1（有用例失败）的通路 ─────────────────────────────
    # 旧代码只覆盖 exit==2（上面那一段），exit==1 既不产生 finding、也不
    # 影响退出码 —— 这是 2026-10-03 实测确认的第二个洞。
    # 分级 P1：run_all exit=1 语义就是「有用例失败」，对应本脚本退出码 1
    # 那一档，不是 P0「数字不可信」。不降级（不是 P2），也不越级成 P0。
    if ra_code == 1 and ra is not None:
        fails = run_all_failure_items(ra, gated)
        detail = "；".join("%s[%s]" % (f, ", ".join(b)) for f, b in fails)
        findings.append((
            "P1",
            "run_all_expected.py 返回 1：**有用例失败**（need_attention=%s）。"
            "非通过用例及各自的具体 lane：%s"
            % (ra.get("need_attention", "?"),
               detail or "（逐例解析没解出条目 —— 桶计数与逐例行可能又不自洽）")))
        say("  · run_all 返回 1：**有用例失败**（%d 条），已计入逐例分类与退出码"
            % len(fails))

    # ── diff_backends.py（能复用就复用）──
    diff = None
    diff_err = None
    if args.quick:
        diff_err = "--quick 模式不跑差分（native 每例约 3.4s，全量约 4min）"
    diff_expected = len(diff_scope) if not args.only else None
    if not args.no_reuse_diff and os.path.exists(DIFF_REPORT):
        cand, cerr = parse_diff_report(DIFF_REPORT)
        # 覆盖度检查（2026-12-21 补）：旧报告只核对「ekoc 指纹 / mtime」，
        # **不核对它覆盖了几例**。实测踩到：先跑一次 `diff_backends.py --only gc_oom`
        # 会把报告文件覆盖成 7 例；接着跑全量 ci_check 看到指纹一致就复用了它，
        # 其余 132 例全成「差分=无」→ NOT_CORROBORATED=132 → exit 1。
        # 所以复用的前提还必须是「报告的行数 / 用例名正好覆盖本轮 diff_scope」。
        if cerr is None and diff_expected is not None:
            missing_rows = [n for n in diff_scope if n not in cand["rows"]]
            if missing_rows or len(cand["rows"]) != diff_expected:
                cerr = ("旧报告只覆盖 %d/%d 例（缺 %d 例，如 %s）—— 多半是 "
                        "`diff_backends.py --only` 留下的局部报告，不能当全量"
                        "结论复用 → 需重跑差分"
                        % (len(cand["rows"]), diff_expected, len(missing_rows),
                           missing_rows[0] if missing_rows else "（无）"))
        if cerr is None and cand.get("fp") == fp:
            diff = cand
        elif cerr is None and cand.get("fp") is None:
            # 报告文件里没有指纹（见 parse_diff_report 的注释）。这时不能
            # 假装校验过：只能拿 mtime 间接判 —— 报告比 ekoc 新，才可能是
            # 这个二进制跑出来的。仍属推断，所以标出来。
            rp_mtime = cand.get("mtime", 0)
            if rp_mtime >= os.path.getmtime(ekoc):
                diff = cand
                diff["fp_unverified"] = True
            else:
                diff_err = ("旧报告早于当前 ekoc，且报告文件里没有指纹可核对，"
                            "无法确认它跑在哪个二进制上 → 需重跑差分")
        elif cerr:
            diff_err = cerr
        else:
            diff_err = ("旧报告的 ekoc 指纹 %s ≠ 当前 %s，需重跑差分"
                        % (cand.get("fp"), fp))
    if diff is None:
        db_args = [] if not args.only else ["--only", args.only]
        code, db_out, db_err = run_script(DIFF_BK, db_args, timeout=7200,
                                          label="diff_backends")
        if code == 2:
            findings.append(("P0", "diff_backends 返回 2 —— 它自己跑不动或"
                                    "ekoc 中途被换过。本轮差分数字无效"))
            diff_err = db_err.strip()[:300] or "diff_backends 返回 2（详见其报告）"
        else:
            cand, cerr = parse_diff_progress(db_out, diff_expected)
            if cerr is None:
                diff = cand
                # 重跑成功 = 之前「旧报告不可核对」这件事已经不影响本轮结论。
                # 不清掉的话，一次成功的重跑仍会因为**旧**报告的抱怨被判 P0
                # （实测：报告里逐例 137/137 一致，却在框架层报「差分数据缺失」）。
                diff_err = None
            else:
                diff_err = cerr
    if diff_err and not args.quick:
        findings.append(("P0", "差分数据缺失：%s" % diff_err))

    # ── golden 可信度 ──
    tiers, tier_summary, audit_findings = load_audit(gated_all)
    if not os.path.exists(AUDIT_MD):
        findings.append(("P0", "golden 分级文件缺席（%s）。**「多少个通过是人审的期望值、"
                               "多少个是从实现抓回去的同义反复」，结构上无法回答** —— "
                               "这是比「有没有测试」更根本的问题"
                        % disp_rel(AUDIT_MD)))
    elif not tiers:
        findings.append(("P1", "golden 分级文件存在但解析不出任何逐例分级 —— "
                               "该文件格式可能已变（本门禁的正则会静默失配）"))
    # 复述别人的审计结论，而不是重新发现一遍 —— 也不丢掉。
    # 标注来源，避免被误读成「本门禁独立复现」。
    for tag, msg in audit_findings:
        findings.append(("P0" if tag.startswith("P0") else "P1",
                         "[来自 .expected-audit.md %s] %s" % (tag, msg)))
    if orphan:
        findings.append(("P1", "有 .expected 没有对应 .eko（孤儿基线，永远不会被比对）：%s"
                        % ", ".join(orphan)))
    if gated_not_differed:
        findings.append(("P1", "**有基线但不在差分范围内**（run_all 只看 .eko+.expected，"
                               "差分额外要求 test_ 前缀）：%s —— 这些用例的通过只被一根轴验证"
                        % ", ".join(gated_not_differed)))

    # 计数用审计作者的权威数；逐例解析数单列，差额如实报出。
    parsed = {}
    for f in gated_all:
        k = tiers.get(f[:-4] + ".expected", "L?")
        parsed[k] = parsed.get(k, 0) + 1
    say("")
    if tier_summary:
        say("golden 可信度: 审计自报 L1=%d  L2=%d  L3=%d  L4=%d（共 %d 份）"
            % (tier_summary.get("L1", 0), tier_summary.get("L2", 0),
               tier_summary.get("L3", 0), tier_summary.get("L4", 0),
               sum(tier_summary.values())))
    else:
        say("golden 可信度: 未分级 —— 缺少 %s" % disp_rel(AUDIT_MD))
    if tiers:
        say("               本门禁逐例解析 L1=%d  L2=%d  L3=%d  L4=%d  未识别=%d（共 %d 份）"
            % (parsed.get("L1", 0), parsed.get("L2", 0), parsed.get("L3", 0),
               parsed.get("L4", 0), parsed.get("L?", 0), len(gated_all)))
        if tier_summary:
            for lv in ("L1", "L2", "L3", "L4"):
                delta = tier_summary.get(lv, 0) - parsed.get(lv, 0)
                if delta:
                    say("                 · %s 审计称 %d，本门禁解析出 %d，差 %d"
                        % (lv, tier_summary[lv], parsed.get(lv, 0), delta))
        gap = len(gated_all) - len(tiers)
        if gap:
            say("               ⚠ %d 份未被审计分层，本门禁一律按「不可信」计 —— "
                "宁可低估可信度，不可高估：" % gap)
            for n in sorted(set(f[:-4] + ".expected" for f in gated_all) - set(tiers)):
                say("                 · %s" % n)
            say("                 （审计文档可能未覆盖这两份，也可能只是没被本门禁的正则"
                "识别到——不要据此认为它们没问题）")
        say("               （L1/L2 = 有独立依据的期望值；L3 = 依赖规范未规定的行为；"
            "L4 = 已污染）")
    say("")

    # ── 静默跳过（必须在交叉归因之前报告，--quick 模式也要显示）──
    only_diff = [f for f in no_golden if f.startswith("test_")]
    nobody = [f for f in no_golden if not f.startswith("test_")]
    if no_golden:
        findings.append(("P1", "**%d 个 .eko 没有 .expected，被 run_all_expected.py:149-150 "
                               "静默跳过**，而汇总行只报 %d 例，不提示差额。"
                               "其中 %d 个被差分工具跑到（只有差分、没基线），"
                               "%d 个无人运行" % (len(no_golden), len(gated_all),
                                             len(only_diff), len(nobody))))
    say("静默跳过:              %d 个（run_all 看不到它们；汇总行不提差额）" % len(no_golden))
    say("                       ├ 仅差分有覆盖、无基线: %d 个" % len(only_diff))
    say("                       └ 完全无人运行:       %d 个" % len(nobody))
    say("")

    # ── 交叉归因 ──
    if args.quick:
        # --quick 只跑 VM。能给的数字就给足，但明确标注「只有一根轴验过」——
        # 这是最容易产生「71/71 全绿」假象的模式，不能让它看起来像完整门禁。
        vm_pass = ra["passed"] if ra else 0
        say("VM:                    %d/%d 通过" % (vm_pass, len(gated)))
        say("native:                未验证（--quick）")
        say("VM-native 逐例比对:     未验证（--quick）")
        say("")
        say("⚠ --quick 只有 VM 一根轴。native 未跑、差分未跑，")
        say("  「通过」未被第二根轴验证过。**不要把这个数字当门禁结论引用。**")
        say("")
        _report_findings(findings, say)
        say("=" * 78)
        say("退出码 2 —— --quick 不是完整门禁，不能用于判定「全绿」")
        say("=" * 78)
        _emit(out_lines, args, json_data={
            "mode": "quick", "ekoc_sha256": fp, "vm_passed": vm_pass,
            "gated": gated_all, "no_golden": no_golden,
            "tiers": tiers, "tier_summary": tier_summary,
            "stale_golden": stale_detail,
            "findings": findings, "exit": 2,
        } if args.json else None)
        return 2

    if ra is None or diff is None:
        say("VM:                    无有效数据" if ra is None else "")
        say("差分:                  无有效数据" if diff is None else "")
        say("")
        _report_findings(findings, say)
        _emit(out_lines, args)
        return 2

    findings.extend(check_run_all_fingerprint(ra_out, expect_fp=fp))
    if diff.get("fp_unverified"):
        findings.append(("P1", "复用的差分报告**不含 ekoc 指纹**（diff_backends.py:311 只把"
                               "它打到 stdout，不写进 :480 的报告文件），只能靠 mtime 间接"
                               "判断它跑在当前二进制上。这是推断，不是校验"))

    rows = diff["rows"]
    # run_all 只打印非 OK 的用例（:191-192 continue），所以「不在逐例列表里」
    # 就等于「双侧都 OK」。这是本脚本唯一能推断通过的路径，依赖上面那个
    # continue —— 改那两个 runner 时这里要同步改。
    both_ok_set = {f for f in gated if f not in ra["status"]}
    per_case = {}
    for f in gated:
        vm, nat = ("OK", "OK") if f in both_ok_set else ra["status"][f]
        per_case[f] = classify_case(f, vm, nat, rows.get(f))

    tally = {}
    for c in per_case.values():
        tally[c] = tally.get(c, 0) + 1

    # ── 汇总（唯一可信数字所在）──
    vm_ok = sum(1 for f in gated if f in both_ok_set or ra["status"].get(f, ("", ""))[0] == "OK")
    nat_ok = sum(1 for f in gated if f in both_ok_set or ra["status"].get(f, ("", ""))[1] == "OK")
    nat_notbuilt = sum(1 for f in gated
                       if f not in both_ok_set and ra["status"].get(f, ("", ""))[1] in NOT_BUILT)
    v_consistent = sum(1 for v in per_case.values() if v == "PASS")
    v_fork = tally.get("FORK", 0)
    v_same = tally.get("BOTH_WRONG_SAME", 0)
    v_anom = tally.get("ANOMALY", 0)
    n_gated = len(gated)

    say("VM:                    %d/%d 通过" % (vm_ok, n_gated))
    say("native:                %d/%d 通过  （未构建 %d：%s）"
        % (nat_ok, n_gated, nat_notbuilt, "/".join(NOT_BUILT)))
    say("VM-native 逐例比对:     一致(且双侧匹配基线) %d | 分叉 %d | 两侧同错 %d | 不一致 %d"
        % (v_consistent, v_fork, v_same, v_anom))
    say("逐例分类:              " + "  ".join("%s=%d" % (k, tally[k])
                                              for k in sorted(tally)))
    say("")

    # ── 「N 个通过」里有多少真的携带信息 ──
    # L3 的用例，其 golden 依赖规范未规定的行为、或直接是从实现抓的。这类用例
    # 通过**只能证明「实现和基线一致」**，而基线本身可能就是实现抄的 ——
    # 它不携带关于实现对错的信息。混进「N 个通过」就是在稀释这个数字。
    if tiers:
        def _tier(f):
            return tiers.get(f[:-4] + ".expected", "L?")
        strong = [f for f in gated if per_case[f] == "PASS" and _tier(f) in ("L1", "L2")]
        weak = [f for f in gated if per_case[f] == "PASS" and _tier(f) == "L3"]
        blind = [f for f in gated if per_case[f] == "PASS" and _tier(f) == "L?"]
        n_pass = len(strong) + len(weak) + len(blind)
        say("可信通过:              %d 例带独立依据（L1/L2） ＋ %d 例仅自证（L3/未分级）"
            % (len(strong), len(weak) + len(blind)))
        if n_pass:
            say("                       即「%d 个通过」中只有 %d 个携带关于实现对错的信息"
                % (n_pass, len(strong)))
        if weak or blind:
            say("                       ⚠ 这 %d 例的通过**不携带独立信息** —— "
                "基线可能来自实现本身" % (len(weak) + len(blind)))
            for f in sorted(weak + blind):
                say("                         %-34s %s" % (f, _tier(f)))
        say("")

    # ── 静默跳过已在上面报告（--quick 也要显示），此处不重复 ──

    # ── 逐例异常清单 ──
    anomalies = {f: c for f, c in per_case.items() if c in BAD_CLASSES}
    if anomalies:
        say("-" * 78)
        say("需要人看的用例 (%d)" % len(anomalies))
        say("-" * 78)
        for f in sorted(anomalies):
            c = anomalies[f]
            vm, nat = ra["status"].get(f, ("OK", "OK"))
            say("  %-34s %-16s vm=%-12s native=%-12s 差分=%s"
                % (f, c, vm, nat, rows.get(f, "无")))
            say("        └ %s" % CATEGORY_NOTE[c])
        say("")
        for c in ("BOTH_WRONG_SAME", "ANOMALY"):
            if tally.get(c):
                findings.append(("P0" if c == "ANOMALY" else "P1",
                                 "出现 %s 分类 %d 例" % (c, tally[c])))
    else:
        say("（逐例无异常：全部 PASS）")
        say("")

    # ── 本轮运行期间 ekoc 有没有被换过 ──
    # diff_backends 自己查（:309/335/472），run_all 不查。门禁层再兜一次，
    # 因为两个数据源跑的不是同一个编译器时，交叉归因整张表都是错的 ——
    # 而并发 session 用 test/swap_ekoc.ps1 换 ekoc 是常规操作。
    fp_end = fingerprint(ekoc)
    if fp_end != fp:
        findings.append(("P0", "**本轮运行期间 ekoc 被换过**（指纹 %s → %s）。"
                               "前后半段不是同一个编译器，本报告的数字全部不可横向比较"
                        % (fp, fp_end)))
    else:
        say("ekoc 指纹:             全程未变（%s）" % fp)

    dir_end = _dir_signature(TESTDIR)
    if dir_end != run_all_dir_sig:
        findings.append(("P0", "**本轮运行期间 test/ 目录被改动**（签名 %s → %s，耗时 %.0fs）。"
                               "并发 session 正在加用例 —— 本报告的用例计数只是"
                               "某一瞬间的快照，且新用例没被跑到"
                        % (run_all_dir_sig, dir_end, time.time() - snap)))
    else:
        say("test/ 目录:            全程未变（%s）" % run_all_dir_sig)
    say("")

    # ── 框架层问题 ──
    _report_findings(findings, say)

    # ── 退出码 ──
    # 优先级：框架层问题(2) > 用例失败(1) > 全绿(0)。
    # 框架层问题压过用例失败，是因为「数字不可信」比「有 bug」更要紧：
    # 前者意味着下面的通过数根本不该被引用。
    hard = any(lv == "P0" for lv, _ in findings)
    # 「有轴没验」也必须让退出码说真话（2026-10-02）。
    # 只认 P0 的话，一份**只有** P2 的报告会拿到 exit 0 —— 那比喊狼更坏：
    # 喊狼教人忽略，exit 0 教人相信一个谎（调用方脚本会以为 native 已验证）。
    degraded = native_axis_unverified is not None
    if hard or no_golden or degraded:
        code = 2
    elif any(c in BAD_CLASSES for c in per_case.values()):
        code = 1
    else:
        code = 0
    if degraded:
        say("⚠ native 轴未验证（%s）——「未验证」不等于「通过」。"
            "本退出码为 2，不代表 native 有缺陷，只代表它没有数据。"
            % native_axis_unverified)
    if args.strict and any(lv == "P1" for lv, _ in findings):
        code = 2
    say("=" * 78)
    say("退出码 %d —— %s" % (code, {0: "全绿", 1: "有用例失败",
                                    2: "框架层问题（静默跳过 / 数据源不自洽 / 有轴未验证）"}[code]))
    say("=" * 78)

    _emit(out_lines, args, json_data={
        "ekoc_sha256": fp, "gated": gated_all, "no_golden": no_golden,
        "tiers": tiers, "tier_summary": tier_summary,
        "per_case": per_case, "tally": tally,
        "findings": findings, "exit": code,
        "expected_manifest": man_detail,
        "stale_golden": stale_detail,
        # 「未验证」要可被**计数**，而不只是可被阅读。想忽略它就必须
        # 刻意读过一个结构化字段 —— 这是对抗习惯性忽略唯一有效的机制。
        "axis_status": {
            "vm": "unverified:toolchain-missing" if degraded else "verified",
            "native": ("unverified:%s" % native_axis_unverified) if degraded
                      else ("unverified:--quick" if args.quick else "verified"),
        },
    } if args.json else None)
    return code


def _report_findings(findings, say):
    say("-" * 78)
    if not findings:
        say("框架层问题: 无")
        say("-" * 78)
        return
    say("框架层问题 (%d)" % len(findings))
    say("-" * 78)
    for lv in ("P0", "P1", "P2"):
        for level, msg in findings:
            if level == lv:
                say("  [%s] %s" % (lv, msg))
    say("")


def _emit(lines, args, json_data=None):
    text = "\n".join(lines)
    try:
        print(text)
    except Exception:
        sys.stdout.write(text.encode("utf-8", "replace").decode("utf-8", "replace"))
    try:
        os.makedirs(os.path.dirname(args.out), exist_ok=True)
        with open(args.out, "w", encoding="utf-8", newline="\n") as f:
            f.write(text + "\n")
        print("权威副本: %s" % args.out)
    except OSError as e:
        print("（报告副本写入失败：%s）" % e, file=sys.stderr)
    if json_data is not None:
        try:
            jpath = os.path.splitext(args.out)[0] + ".json"
            with open(jpath, "w", encoding="utf-8", newline="\n") as f:
                json.dump(json_data, f, ensure_ascii=False, indent=2)
            print("机器可读: %s" % jpath)
        except OSError as e:
            print("（JSON 写入失败：%s）" % e, file=sys.stderr)


if __name__ == "__main__":
    sys.exit(main())