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
AUDIT_MD = os.path.join(TESTDIR, ".expected-audit.md")
CI_ART = os.path.join(ROOT, "build", "agent-ci")
DIFF_ART = os.path.join(ROOT, "build", "agent-diff", "artifacts")
DIFF_REPORT = os.path.join(DIFF_ART, "diff_backends_report.txt")


def find_ekoc():
    """优先 EKO_BIN，其次 interpreter/ekoc.exe，与两个 runner 的口径一致。"""
    return os.environ.get("EKO_BIN") or os.path.join(ROOT, "interpreter", "ekoc.exe")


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
RE_BOTH_SUM = re.compile(r"^====\s*(\d+)\s*cases:\s*(\d+)\s*both-ok\s*/\s*(\d+)\s*need attention\s*====", re.M)
RE_CASE_STATUS = re.compile(
    r"^\s*(?:\[FAIL\]\s+)?(\S+\.eko)\s+vm=(\S+)\s+native=(\S+)\s*$", re.M)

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


def parse_run_all(stdout, expected_total):
    """解析 --target both 的输出。

    格式来源：run_all_expected.py:246（桶计数）、:256（汇总）、
    :196 与 :252-253（逐例 vm=/native=）。

    **只出现非 OK 的用例**（:191-192 continue），所以两边都 OK 的用例不在
    逐例列表里 —— 桶计数是它们的唯一来源。这一点在 classify 里靠
    both_ok 集合补齐，不会把「没出现在列表里」误判成「失败」。
    """
    buckets = {k: int(v) for k, v in RE_BUCKET.findall(stdout)}
    m = RE_BOTH_SUM.search(stdout)
    if not m:
        return None, "run_all 输出里找不到 '==== N cases: X both-ok / Y need attention ====' 汇总行"
    total, both_ok, need_attention = int(m.group(1)), int(m.group(2)), int(m.group(3))
    if total != expected_total:
        return None, ("run_all 跑的是 %d 例，与目录扫描得到的 %d 例不一致 —— "
                      "两个数据源的用例集合对不上，结论不能合并"
                      % (total, expected_total))
    if sum(buckets.values()) != total:
        return None, ("桶计数合计 %d ≠ 总数 %d，输出被截断或格式变了"
                      % (sum(buckets.values()), total))

    status = {}
    for name, vm, nat in RE_CASE_STATUS.findall(stdout):
        if name not in status:          # :196 和 :252-253 会重复同一行
            status[name] = (vm, nat)
    return {"total": total, "buckets": buckets, "status": status,
            "both_ok": both_ok, "need_attention": need_attention}, None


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
    run_all_expected.py **没有**这个检查，所以本脚本必须替它补上。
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
    cmd = [sys.executable, script] + extra_args
    t0 = time.time()
    p = subprocess.run(cmd, capture_output=True, timeout=timeout)
    out = p.stdout.decode("utf-8", "replace")
    print("  · %-22s exit=%s  用时 %.1fs" % (label, p.returncode, time.time() - t0))
    return p.returncode, out, p.stderr.decode("utf-8", "replace")


def check_run_all_fingerprint(run_all_stdout):
    """run_all_expected.py 不报 ekoc 指纹（实测：搜 sha256/hashlib/fingerprint
    零命中），而 diff_backends.py 自己前后对比（:309/335/472）。

    这意味着**无法确认 run_all 的结果跑在哪个二进制上**。并发 session 用
    test/swap_ekoc.ps1 换 ekoc 是常规操作，所以这是个真实的、且不可从本脚本
    侧消除的盲区。定为 P1（结构性缺陷），不是 P0 —— 因为它是长期的框架弱点，
    而不是本轮数据的偶发错误；--strict 会把它升级为 exit 2。
    """
    if RE_FP.search(run_all_stdout or ""):
        return []
    return [("P1", "**run_all_expected.py 不报 ekoc 指纹**（该脚本不做这项检查，"
                   "而 diff_backends.py:309/335 会做）—— 无法确认 VM/native 数字"
                   "跑在哪个二进制上。若本轮期间有人换过 ekoc，交叉归因失效。"
                   "根治要改 run_all_expected.py，不在本工具授权范围内")]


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
    say("ekoc        : %s" % os.path.relpath(ekoc, ROOT))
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

    missing = [p for p in (RUN_ALL, DIFF_BK) if not os.path.exists(p)]
    if missing:
        say("FATAL: 缺少数据源脚本：%s" % ", ".join(missing))
        _emit(out_lines, args)
        return 2

    # ── 用例发现（与 run_all:149-150 同口径）──
    all_eko, gated_all, no_golden, orphan = discover()
    # 有基线但不在差分范围内 = run_all 会跑、差分永远不跑。这是个真实的
    # 覆盖缝隙，且没有任何工具会主动报（见报告 P1-4）。
    gated_not_differed = [f for f in gated_all if not f.startswith("test_")]
    diff_scope_all = [f for f in gated_all if f.startswith("test_")]
    # 本轮实际参与归因的集合（--only 会缩小它）。所有「逐例」结论都只覆盖
    # gated_scope —— 集合外的用例绝不会被算成通过，也不会算成失败。
    gated = [f for f in gated_all if (not args.only or args.only in f)]
    diff_scope = [f for f in diff_scope_all if (not args.only or args.only in f)]
    say("用例发现    : test/ 下 .eko 共 %d 个" % len(all_eko))
    say("             有基线（run_all 的范围）%d 个" % len(gated_all))
    say("             其中 test_ 前缀（差分的范围）%d 个" % len(diff_scope_all))
    say("             本轮归因范围: %d 个%s" % (len(gated),
                                            "" if not args.only else "（--only 过滤）"))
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
    if ra_code == 2:
        findings.append(("P0", "run_all_expected.py 返回 2 —— 它自己没跑起来"
                                "（找不到 ekoc）。本轮 VM/native 数字全部无效"))
        say("  · run_all 返回 2，本轮无效")
        say(ra_err.strip()[:300])
    ra, ra_err2 = (None, None)
    if ra_code != 2:
        parser = parse_run_all_vm if args.quick else parse_run_all
        ra, ra_err2 = parser(ra_out, len(gated))
        if ra_err2:
            findings.append(("P0", "run_all 输出解析失败：%s" % ra_err2))

    # ── diff_backends.py（能复用就复用）──
    diff = None
    diff_err = None
    if args.quick:
        diff_err = "--quick 模式不跑差分（native 每例约 3.4s，全量约 4min）"
    diff_expected = len(diff_scope) if not args.only else None
    if not args.no_reuse_diff and os.path.exists(DIFF_REPORT):
        cand, cerr = parse_diff_report(DIFF_REPORT)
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
                        % os.path.relpath(AUDIT_MD, ROOT)))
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
        say("golden 可信度: 未分级 —— 缺少 %s" % os.path.relpath(AUDIT_MD, ROOT))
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

    findings.extend(check_run_all_fingerprint(ra_out))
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
    if hard or no_golden:
        code = 2
    elif any(c in BAD_CLASSES for c in per_case.values()):
        code = 1
    else:
        code = 0
    if args.strict and any(lv == "P1" for lv, _ in findings):
        code = 2
    say("=" * 78)
    say("退出码 %d —— %s" % (code, {0: "全绿", 1: "有用例失败",
                                    2: "框架层问题（静默跳过 / 数据源不自洽）"}[code]))
    say("=" * 78)

    _emit(out_lines, args, json_data={
        "ekoc_sha256": fp, "gated": gated_all, "no_golden": no_golden,
        "tiers": tiers, "tier_summary": tier_summary,
        "per_case": per_case, "tally": tally,
        "findings": findings, "exit": code,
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