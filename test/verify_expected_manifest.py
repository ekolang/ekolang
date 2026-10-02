#!/usr/bin/env python3
# -*- coding: utf-8 -*-
r"""防线 2 —— `.expected` 哈希清单校验（B04 §4.3 / 收口清单 E16）。

── 为什么需要这个 ────────────────────────────────────────────────

威胁**已核实**,不是假想（§4.3 表格,本机实测）:

  test/gen_expected.py:22-25   先无条件写 .expected,**之后**才检查 rc
                              ⇒ 程序失败也照样把错误输出固化成基线
  test/mkexpected.py:46       先用 VM 输出覆盖 golden,之后才比 native

也就是说**「顺手跑一下 gen_expected」这一个动作就能把当前错误行为变成规范**,
而且不留任何痕迹:门禁会变绿,报告里通过数还变好看了。

防线 1（gen_expected/mkexpected 默认拒绝覆盖,覆盖必须显式 `--force`）堵死了
「顺手跑」这个入口。本脚本是**第二道**,抓防线 1 漏掉的那一类:
**显式改了 golden,但清单没跟着改**。

它不是靠「禁止改」��而是靠**让改动显眼**:清单进版本控制,89 行哈希任何一行
变了都会出现在 review 的 diff 里 —— 要改 golden 就必须同时改清单,想在 review 里
藏住它就得同时改两个文件,而这两处改动的动机完全不同,不容易顺手一起做。

════════════════════════════════════════════════════════════════════════
【E16 收口】`--update` 洗白通道:从「按磁盘重算」改成「按磁盘重算 + 用第三方源验证」
════════════════════════════════════════════════════════════════════════

── 漏洞的精确形状（`doc/b04-verify-Y4-boundaries.md` §3.3 实测复现）──

原实现里防线 2 的检测能力**完全等于「清单 == 磁盘」这一个等式**。清单是从磁盘
算出来的,所以 `--update` 在定义上就是「让等式成立」。沙箱实验 2 造了一对
`bogus_case.eko`(只 print("hello")) + `bogus_case.expected`
("SEGFAULT AT 0x0\ntotally wrong output"),一次 `--update` 之后校验 exit 0、
门禁全绿。抓得住的是「改了 golden 没改清单」,抓不住的是:

  (a) 「golden 和清单一起改」  ← 威胁模型里要挡的**正是**这件事
  (b) 「golden 内容是错的」    ← 清单不判断内容对错

── 本轮的两道闸 ──────────────────────────────────────────────────

**闸 1:`--update` 不再能改任何已登记条目的哈希（append-only）。**

  这是关键改动。原来 `--update` 是「把磁盘当前状态整体写进清单」,于是
  「改 golden → `--update`」这两步之后,原始哈希在清单里被**覆盖**掉了,
  review 只能看到新哈希,看不出「它刚才被换过」。

  现在:
    · `--update` 只能**新增**登记（磁盘有、清单没有的 .expected）。
    · 已登记且磁盘哈希**不同**的条目 → **拒绝**,列出并退出非 0,
      要求改走 `--amend`。
    · 首次登记时把当时的哈希**永久冻结**在 `first_registered_sha256`,
      之后任何修订都只能**追加**到 `amendments[]`（from / to / at / reason）,
      `sha256` 是「当前值」,`first_registered_sha256` 是「历史值」,两者都在。

  于是「先改 golden 再登记就合法」这条路被切断了:合法修订必须留下
  `{from, to, at, reason}` 四元组,而 `from` 永远指向当初登记的那个哈希。
  原始哈希从此不可销毁 —— 无论 `--update` 跑多少次。

**闸 2:`--amend` 必须能复现,且必须写理由。**

  `--amend` 会用**固定的基线 exe**（`EKO_BIN` 或 `interpreter\ekoc.exe`）
  实跑同名 `.eko`,要求 **两个 GC 后端**（`--gc=none` / `--gc=mark-sweep`）
  的 stdout 都与 `.expected` **逐字节相同**。不一致就拒绝写入、退出非 0。
  理由（`--reason`,≥8 字,不在占位词表里）与时间戳一并落进 `amendments[]`。

  这把「登记一份没有任何程序能产生的基线」变成了不可能 —— 也就是上面 (b)。
  Y4 §3.3 的两条沙箱实验现在都过不去:实验 2（错基线）被闸 2 拦,
  实验 1（孤儿基线）没有同名 `.eko`,闸 2 直接判「无法复现」。

  执行的 exe 的 sha256 一并记进每条登记,`verify` 时会报出「登记时的 exe」
  与「当前 exe」是否一致 —— 基线换了之后,旧登记的可信度就该被重新审视。

── 这两道闸**不能**做什么（写在这里是为了不让下一个人高估它）──

  1. **不能判断「golden 的内容对不对」。** 闸 2 只要求「有程序能产出它」。
     如果程序本身有 bug,而 golden 如实记录了这个 bug 的输出,闸 2 放行 ——
     因为它确实能复现。内容对错仍然只能靠人审 golden 的 diff。
     **这是有意的分工,不是漏洞**:闸 2 挡的是「凭空捏造的基线」,
     不是「如实记录的 bug」。后者是防线 1 + review 的职责。
  2. **挡不住「改 golden + `--amend`」这一对动作。** 它能让这一对动作
     **留下不可销毁的记录**（`from` 指向原哈希、带时间、带理由）,
     但不能禁止它。要禁止需要 CODEOWNERS / 审批流,不在本文件权限内。
  3. **`gen_unit_tests.py:137,142` 仍是无闸写入路径**（本文件无权修改它）。
     本文件能做的是让后果可见:它写的 10 份 `test_unit*.expected`
     **全部已在清单里登记**（实测 10/10）,所以跑它一次若内容有变,
     `verify` 立刻报「哈希不符」P0。但若紧接一次 `--amend`,
     闸 2 不会拦 —— 因为那些 golden 确实能由 `.eko` 复现（实测 10/10）。
     **残留:一个 Python 计算体、与 VM 无因果关系的写入路径。**
     修法在 `gen_unit_tests.py` 侧（加 `--force` + 复用 `gen_expected.py`）。

── 清单 schema（v2）──────────────────────────────────────────────

    files[<name>.expected] = {
      "sha256":                  当前登记的哈希（= 校验对象）
      "bytes" / "lines":         归一后的大小与行数
      "first_registered_sha256": **首次登记时的哈希,永不改变**
      "registered_at":           首次登记时间（ISO8601, 本机时区）
      "amend_count":             len(amendments)
      "amendments": [ {from,to,at,reason}, ... ]   只追加
      "verified_by": { "ekoc_sha256": ..., "gc_modes": [...] }   仅 --amend 写入
    }

  **v1 清单（无这些字段）仍可校验**,但会报一条 P0:schema v1 没有修订历史,
  闸 1 未生效。`--update` 会把**哈希未变**的 v1 条目就地升级成 v2
  （`first_registered_sha256` 取 v1 记的那个值 —— 那是它当初登记的值,不是新采信的）;
  哈希已变的条目不升级,走 `--amend`。

── 不变量自检（verify 模式会查）────────────────────────────────────

  对每条 v2 登记:
    · `amend_count == len(amendments)`
    · `amendments[0].from == first_registered_sha256`
    · `amendments[i].to == amendments[i+1].from`（链不断）
    · `amendments[-1].to == sha256`,或 `sha256 == first_registered_sha256` 且
      `amendments == []`
    · 每条 amendment 的 `reason` 非空、`at` 非空

  任何一条不成立 = **有人手工编辑了 JSON 把哈希换掉而没留记录** → P0。
  这是闸 1 的兜底:即使绕过 `--update`/`--amend` 直接改清单,也会被抓。

── 为什么哈希前要做行尾归一（这一步是必需的,不是洁癖）──────────

`.gitattributes` 声明 `*.expected text eol=lf`,而本机 `core.autocrlf=true`。
后果是**同一个文件在不同机器上磁盘字节不一样**:

    git blob（仓库里存的）        LF
    本机工作区 test_arith_coerce  CRLF
    任意 Linux / CI runner       LF

如果直接哈希磁盘原始字节,清单里就有几十个值是**本机专属**的:
换台机器、或者任何 fresh clone / CI runner,立刻全部报假 P0。
假 P0 比没有门禁更糟 —— 它会把人训练成忽略这个脚本。

所以哈希的对象是**归一后的规范形式**(CRLF→LF)。实测依据:
归一后的字节与 `git cat-file blob` 的输出**逐字节相同**,
即本脚本哈希的就是 git blob 本身。清单因此与机器无关、可进版本控制。

（归一是单向的 LF 化,不做反向转换:仓库契约是 LF,归一方向与 `.gitattributes` 一致。）

── 报告哪些是 P0 ────────────────────────────────────────────────

| 情形 | 级别 | 为什么 |
|---|---|---|
| 某 .expected 哈希与清单不符          | **P0** | golden 被改了 —— 这正是要抓的 |
| 磁盘上有 .expected 但清单里没有      | **P0** | 新用例带了 golden 但没登记,清单从此漏盯它 |
| 清单里有、磁盘上已没有              | **P0** | 用例被删/被改名,清单变成僵尸条目 |
| .expected 没有同名 .eko             | **P0** | 没有任何 runner 会比对它,它是**永不生效的基线** |
| 清单文件缺失/损坏/算法不符          | **P0** | 「无法校验」不能当「通过」 |
| **清单 schema 是 v1**               | **P0** | 闸 1 未生效,`--update` 仍能覆盖历史哈希 |
| **v2 条目不变量不成立**             | **P0** | 有人手工改清单绕过 `--amend` |

**`.eko` 有而 `.expected` 没有 → 只报事实,不定 P0。**

这一条是刻意的:本仓库有一批这种用例（`ci_check.py` 的 `no_golden` 口径）,
把它定成 P0 会让本脚本在干净仓库上永远退 2,而那**不是本脚本该管的账** ——
`ci_check.py` 已经用 `no_golden` 占了同一个退出码（2）。
两处都退 2 会让人分不清是哪道防线报的。所以这里只如实报出事实与名单,
门禁的所有权仍在 `ci_check.py`（B4.5 接入）。

清单里的这个名单每次都从目录**扫描**得出,不是写死的数字 ——
实测本轮开工时是 42,几分钟后另一条线加了 `nogc_escape_return_array.eko`
就变成 43。写死的数字第二天就是错的。

── 合法改动流程（不要手改清单）────────────────────────────────────

    1. 改 .expected（或用 gen_expected.py --force / mkexpected.py --force 重新生成）
    2a. **新增**基线（磁盘有、清单无）:
        python test\verify_expected_manifest.py --update
        → 只登记新文件；已登记条目一个字节都不动
    2b. **修订**已登记基线（清单有、磁盘已改）:
        python test\verify_expected_manifest.py --amend <name> --reason "<为什么这是对的>"
        → 先用基线 exe 实跑复现，复现不了就拒绝写
        → 追加 {from,to,at,reason}，first_registered_sha256 不动
    3. 提交时**必须**同时包含 .expected 和 .expected-manifest.json 的改动

第 2 步只写清单文件,**永远不碰任何 .expected**。

`--update` / `--amend` 都支持 `--dry-run`:只打印将要发生什么,不写盘。

**审查 `--amend` 记录时请看 `reason` 与 `first_registered_sha256`** ——
一条没有理由、或理由是「修好了」之类占位词的 amendment,本身就是信号。

── 用法 ──────────────────────────────────────────────────────────

    python test\verify_expected_manifest.py                          # 校验（默认）
    python test\verify_expected_manifest.py --update [--dry-run]     # 只登记新文件
    python test\verify_expected_manifest.py --amend <name> --reason "<理由>"
    python test\verify_expected_manifest.py --json                  # 机器可读结果
    python test\verify_expected_manifest.py --out <路径>

退出码（与 ci_check.py:856-858 的「框架层问题」同档）:
    0  清单与磁盘完全一致
    2  有 P0（哈希不符 / 未登记 / 僵尸条目 / 孤儿基线 / 清单不可用
              / schema v1 / v2 不变量被破坏）
    2  `--amend` 复现失败 / `--update` 遇到已登记条目哈希不同（都是「拒绝写入」）

── 纪律 ──────────────────────────────────────────────────────────

本脚本**只读** `test\*.expected`,不写、不改、不删任何一个。
唯一的写出口是 `--update` / `--amend` 下的清单 JSON 自身。
不改 `test\run_all_expected.py`、不改 `tools\ci_check.py`（B4.5 才接入,需独占窗口）。
"""
import argparse
import datetime
import hashlib
import json
import os
import subprocess
import sys

# 控制台是 GBK,而摘要里有中文和记号,直接 print 可能抛 UnicodeEncodeError
# 把整轮结果丢掉。照抄 ci_check.py:98-102 的做法。
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except AttributeError:
    pass

HERE = os.path.dirname(os.path.abspath(__file__))          # .../ekolang/test
ROOT = os.path.dirname(HERE)
TESTDIR = HERE
MANIFEST = os.path.join(HERE, ".expected-manifest.json")

ALGORITHM = "sha256"
NORMALIZATION = "crlf->lf"

MANIFEST_VERSION = 2          # v2 = 带 first_registered_sha256 / amendments（闸 1）
SCHEMA_WITHOUT_HISTORY = 1   # v1 = 只有 sha256/bytes/lines，`--update` 能覆盖历史

# 与 run_all_expected.py:127 / gen_expected.py:26 同一取值口径。
EKO = os.environ.get("EKO_BIN") or os.path.join(ROOT, "interpreter", "ekoc.exe")

# 复现闸的取值,同样抄 run_all_expected.py:451（默认两个后端都跑）。
REPRO_GC_MODES = ("none", "mark-sweep")
REPRO_TIMEOUT = 120

# 「输出顺序无关」的标记。**与 run_all_expected.py:213 的 UNORDERED_MARKERS
# 逐字相同** —— 不另发明一套标记名,否则同一个程序在两个门禁里一个顺序敏感
# 一个顺序不敏感,而分歧没有任何地方能看出来。
UNORDERED_MARKERS = ("diff: unordered", "输出顺序无关")


def is_unordered(eko_path):
    """同名同实现于 run_all_expected.py:216,不重新定义判据。"""
    try:
        src = open(eko_path, encoding="utf-8", errors="replace").read()
    except OSError:
        return False
    return any(m in src for m in UNORDERED_MARKERS)

# `--amend --reason` 的最低要求。8 个字是「至少是一句话,不是一个符号」。
MIN_REASON_CHARS = 8
# 占位词:这些「理由」不含任何信息,写了等于没写。
PLACEHOLDER_REASONS = {
    "", "-", "--", "n/a", "na", "none", "null", "nil", "ok", "okay",
    "fix", "fixed", "update", "updated", "regen", "regenerated",
    "test", "testing", "tmp", "temp", "debug", "wip", "tbd", "todo",
    "修好了", "修正", "更新", "重新生成", "测试", "临时", "不知道",
}

# 与 ci_check.py:148-162 的 discover() 同一口径：非递归地扫 test/ 顶层。
# 子目录（如 test/lib/）里的 .expected 不在本清单范围内 —— 与门禁口径一致,
# 否则清单会比门禁多盯一些文件,报出「有 .expected 未登记」这种假 P0。
RECURSE = False

SEP = "=" * 78
RULE = "-" * 78


def now_iso():
    """本机时区的 ISO8601 秒级时间戳。清单里的时间全用它。"""
    return datetime.datetime.now().astimezone().replace(microsecond=0).isoformat()


def disp_rel(path):
    """尽量显示成相对 ROOT 的短路径；跨盘符（$env:EKO_BIN 指到别的盘）时退回绝对路径。

    os.path.relpath 跨盘符会抛 ValueError,那会让 `--update`/`--amend` 变成
    抛栈崩掉而不是干净地拒绝 —— 一个拒绝机制自己崩掉,等于没有。
    """
    try:
        return os.path.relpath(path, ROOT)
    except ValueError:
        return path


def sha256_normalized(path):
    """返回 (归一后 sha256, 归一后字节数, 原磁盘字节数, 归一后换行符个数)。

    归一 = CRLF→LF。理由见模块文档「为什么哈希前要做行尾归一」。
    原磁盘字节数一并返回,只为在报告里说明「这个文件在工作区是 CRLF 但清单按 LF 算」,
    避免有人对着哈希值反复怀疑是脚本算错了。
    """
    with open(path, "rb") as f:
        raw = f.read()
    norm = raw.replace(b"\r\n", b"\n").replace(b"\r", b"\n")
    return hashlib.sha256(norm).hexdigest(), len(norm), len(raw), norm.count(b"\n")


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def discover():
    """复刻 ci_check.py:148-162 的 discover(),返回 (all_eko, gated, no_golden, orphan)。"""
    all_eko = sorted(f for f in os.listdir(TESTDIR) if f.endswith(".eko"))
    exp_names = set(f for f in os.listdir(TESTDIR) if f.endswith(".expected"))
    gated, no_golden = [], []
    for f in all_eko:
        (gated if f[:-4] + ".expected" in exp_names else no_golden).append(f)
    orphan = sorted(exp_names - set(f[:-4] + ".expected" for f in all_eko))
    return all_eko, gated, no_golden, orphan


def scan_expected():
    """返回 {文件名: (sha256, norm_bytes, raw_bytes, lines)}。"""
    out = {}
    for name in sorted(os.listdir(TESTDIR)):
        if not name.endswith(".expected"):
            continue
        out[name] = sha256_normalized(os.path.join(TESTDIR, name))
    return out


# ═════════════════════════════════════════════════════════════════════
# 无基线豁免。**缺了它, 合法无基线会永久掩盖真正的新孤儿。**
# ═════════════════════════════════════════════════════════════════════
#
# 问题的形状（实测, 2026-10-02）：
#   test/ 下有 39 个 .eko 没有 .expected。门禁只能报「39 个没有基线」,
#   而这句话对**每一个**新加的没基线用例都一模一样。于是 34 条早就该有
#   结论的用例 + 1 条今天新加的漏网用例, 门禁给出的信号**完全相同** ——
#   新孤儿就这样被淹在里面, 而且是永久的。
#
# 缺的不是检测（检测早就有了），是**豁免**。
#
# 所以这里不「让它们别报了」，而是把「本来就该没有基线」写成一份
# **带理由、带证据、带批准人、带日期**的表，并且让它双向可查：
#   · 少了豁免  -> 门禁红（有 .eko 无 .expected 且无豁免）
#   · 多了豁免  -> 门禁红（豁免指向已有基线 / 不存在的用例 = 该清理了）
#   · 豁免残缺  -> 门禁红（缺 reason / evidence / approved_by / approved_at）
EXEMPTIONS = os.path.join(HERE, ".no-baseline-exemptions.json")
EXEMPT_REQUIRED = ("reason", "evidence", "approved_by", "approved_at")


def load_exemptions():
    """返回 (exmap, problems)。exmap = {case: 记录}；problems = 错误说明列表。

    文件不存在**不算错** —— 没有豁免表时全部 no_golden 都算未豁免，
    门禁照样红。那是「一条都没批过」的诚实状态，不是崩溃。
    """
    problems = []
    if not os.path.exists(EXEMPTIONS):
        return {}, problems
    try:
        with open(EXEMPTIONS, "r", encoding="utf-8") as f:
            man = json.load(f)
    except (OSError, ValueError) as e:
        return {}, ["豁免表读不出来: %s（无法校验 ≠ 通过）" % e]

    exmap = {}
    for i, a in enumerate(man.get("exemptions", [])):
        if not isinstance(a, dict):
            problems.append("豁免[%d] 不是对象" % i)
            continue
        case = (a.get("case") or "").strip()
        if not case:
            problems.append("豁免[%d] 没有 case" % i)
            continue
        if not case.endswith(".eko"):
            problems.append("豁免[%d] case=%r 不以 .eko 结尾" % (i, case))
            continue
        if case in exmap:
            problems.append("豁免表里 %s 出现两次 —— 一条用例只能有一个理由，"
                            "两条理由必有一条是过期的" % case)
            continue
        missing = [k for k in EXEMPT_REQUIRED
                   if not str(a.get(k) or "").strip()]
        if missing:
            problems.append("豁免 %s 缺 %s —— 豁免必须可审计：谁批的、为什么、"
                            "什么时候、以及凭什么（evidence）" % (case, "、".join(missing)))
            continue
        if (a.get("reason") or "").strip().lower() in PLACEHOLDER_REASONS:
            problems.append("豁免 %s 的 reason 是占位词 —— 写了等于没写" % case)
            continue
        exmap[case] = a
    return exmap, problems


def check_exemptions(no_golden, disk):
    """核对豁免表与磁盘现状。返回 (未豁免, 失效豁免, 说明行)。

    双向都查，是这个机制能不能被信任的关键：
      只查「少了」的话，一张早就过期的豁免表可以永远躺着，
      而它正在给一条**新加的**用例提供非法豁免。
    """
    exmap, problems = load_exemptions()
    lines = ["豁免表:                %s（%d 条）"
             % (disp_rel(EXEMPTIONS), len(exmap))]

    unexempted = sorted(set(no_golden) - set(exmap))
    # 失效：指向不存在的 .eko，或指向已经有基线的用例
    dead = sorted(c for c in exmap if c not in no_golden)
    for c in dead:
        if c[:-4] + ".expected" in disk:
            why = "它已经有 .expected 了 —— 豁免该删掉，基线该进清单"
        else:
            why = "磁盘上已经没有这个 .eko —— 僵尸豁免"
        problems.append("豁免 %s 已失效：%s" % (c, why))
    for c in unexempted:
        lines.append("  ! %-30s 有 .eko 无 .expected 且**无豁免**" % c)
    return unexempted, dead, problems, lines


# mtime 比较的容差。同一秒内写盘的两个文件，st_mtime 可能差几十微秒
# （NTFS / ext4 的时间戳精度），那不叫「.expected 过期」。
MTIME_TOLERANCE_S = 1.0


def scan_stale():
    """返回 [(.expected 名, 落后秒数)]，按落后从多到少排。

    只看「有同名 .eko」的配对 —— 没有 .eko 的孤儿基线是另一个问题（下面那段）。

    **这个结果的权重必须配着读**：mtime 是**工作副本局部**的。
      · git 不保存 mtime。全新 clone 里所有文件都接近 checkout 时刻，
        本函数会返回空列表 —— 而基线照样可能是不对的。
      · 一次批量拷贝 / 批量 touch 会让整片文件同时「变旧」，
        造成成片假阳性。本仓库实测 `test_defer.expected` 落后 652 分钟，
        它的 `.eko` mtime 是 09-29 10:43 —— 与一整批文件同一时刻，
        是批量操作的痕迹，不是「有人改了这个用例」。
    所以它只用来决定「先看哪几个」，真正的判据是 `--reproduce-all`。
    """
    out = []
    for name in sorted(os.listdir(TESTDIR)):
        if not name.endswith(".expected"):
            continue
        eko = os.path.join(TESTDIR, name[:-len(".expected")] + ".eko")
        exp = os.path.join(TESTDIR, name)
        if not os.path.exists(eko):
            continue
        lag = os.path.getmtime(eko) - os.path.getmtime(exp)
        if lag > MTIME_TOLERANCE_S:
            out.append((name, lag))
    out.sort(key=lambda t: -t[1])
    return out


# ═════════════════════════════════════════════════════════════════════
# 闸 2：复现。`--update`(仅新增)与 `--amend` 都要过这一关。
# ═════════════════════════════════════════════════════════════════════

def reproduce_verdict(name, eko_bin=None):
    """跑一遍并给出**带归因**的判定。

    返回 (ok, detail, kind)：

      ok       两个 GC 模式都逐字节复现
      order    输出的**行集合**与基线完全一样，只是顺序不同
      content  行集合就不同（真的内容失配）
      runtime  程序自己失败 / 超时 / 跑不起来
      orphan   没有同名 .eko

    为什么要多一个 `order`（2026-10-02 实测踩到）：
    ----------------------------------------------------
    全量复现第一次给 88/89（`test_goroutine` 挂），十几分钟后**同一 exe、
    同一 .eko**（mtime 09-29 20:21、sha256 都没变）再跑给 89/89。
    所以差异**不可能**来自文件被改，只可能来自同一输入两次跑出不同字节。
    单独测率：30 轮 × 2 模式 → `--gc=none` 19/30、`--gc=mark-sweep` 18/30。
    差异内容是 **goroutine 完成顺序**（worker A..E 的打印次序）。

    原来的实现把这种失配一律报成「基线复现失败」。后果很具体：
    **这条 P0 会随机红。** 一个随机红的门禁比没有门禁更糟 —— 人没法把
    「这次红」和自己的改动对应起来，于是要么学会忽略它（连带忽略真的
    坏基线），要么每次都去查错方向。

    判「顺序」而不是「重试到过就算」的理由：重试仍然是抛硬币。
    按上面量到的率，单个 case 一次跑「两个模式都过」的概率约 0.38；
    只重试 1 次的话，被误判成「确定性失配」的概率还有 0.62² ≈ **39%**。
    而「行集合相同、顺序不同」是**确定性可判**的：同一次比较就能定性，
    不依赖运气，也不依赖重试次数。
    """
    eko_bin = eko_bin or EKO
    if not os.path.exists(eko_bin):
        return False, ("基线 exe 不存在: %s（设 $env:EKO_BIN 指向可用副本）"
                       % eko_bin), "runtime"

    base = name[:-len(".expected")]
    src = os.path.join(TESTDIR, base + ".eko")
    if not os.path.exists(src):
        return False, ("没有同名 .eko（%s），无法复现 —— 它本身就是孤儿基线，"
                       "任何 runner 都不会比对它" % (base + ".eko")), "orphan"

    with open(os.path.join(TESTDIR, name), "rb") as f:
        exp = f.read().replace(b"\r\n", b"\n").replace(b"\r", b"\n")
    exp_lines = exp.splitlines()
    unordered = is_unordered(src)

    done = []
    for gc in REPRO_GC_MODES:
        args = [eko_bin, "--gc=" + gc, "--no-cache", os.path.abspath(src)]
        try:
            # cwd=ROOT 是硬约束,不是习惯:Lexer::config() 用相对路径探 keywords.json
            # （见 run_all_expected.py 的 §cwd 是硬约束）。cwd 不在 ekolang/ 里就探不到,
            # 于是 `+=` 等操作符不被识别,报出一句与根因无关的「全角标点」错误。
            r = subprocess.run(args, capture_output=True, timeout=REPRO_TIMEOUT, cwd=ROOT)
        except subprocess.TimeoutExpired:
            return False, ("%s: --gc=%s 跑 %ds 未退出"
                           % (base, gc, REPRO_TIMEOUT)), "runtime"
        except OSError as e:
            return False, "无法执行 %s: %s" % (eko_bin, e), "runtime"
        if r.returncode != 0:
            return False, ("%s: --gc=%s rc=%d —— 程序自己失败，"
                           "它的输出不能当基线" % (base, gc, r.returncode)), "runtime"
        out = r.stdout.replace(b"\r\n", b"\n").replace(b"\r", b"\n")
        if out != exp:
            out_lines = out.splitlines()
            # 源码自己声明了「输出顺序无关」时,按行集合判定 —— 与
            # run_all_expected.py:361 compare() 同一口径。
            #
            # 为什么必须在这里也认这个标记（实测,2026-10-02）：
            #   test_goroutine / test_coroutine_args 的源码第 1 行就写着
            #   `// diff: unordered`,而 run_all_expected 对它们是**顺序无关**的,
            #   于是那个门禁从来不会因为交错而红。
            #   但本函数逐字节比,所以同一份程序在这里是掷硬币：
            #   实测 180 次里只有 157 次逐字节相同,而**行集合 180/180 全同**。
            #   换句话说,这里报出来的「基线复现失败」不是坏了,是并发程序的
            #   一次合法交错 —— 而一个随机红的门禁比没有门禁更糟。
            if unordered and sorted(out_lines) == sorted(exp_lines):
                done.append(gc)
                continue
            if sorted(out_lines) == sorted(exp_lines):
                return False, ("%s: --gc=%s 行集合与基线**完全相同**、只是顺序不同"
                               "（实际 %d 字节 / 基线 %d 字节）。源码**没有**声明"
                               "「输出顺序无关」,所以这是需要人判断的顺序敏感基线"
                               % (base, gc, len(out), len(exp))), "order"
            got = out.decode("utf-8", "replace").splitlines()[:2]
            return False, ("%s: --gc=%s 实际输出与 .expected 不一致"
                           "（实际 %d 字节 / 基线 %d 字节，行数 %d vs %d）实际开头: %s"
                           % (base, gc, len(out), len(exp), len(out_lines),
                              len(exp_lines),
                              " | ".join(got)[:120] or "(空)")), "content"
        done.append(gc)

    return True, "两个后端均逐字节复现（%s）" % ", ".join("--gc=" + g for g in done), "ok"


def reproduce_expected(name, eko_bin=None, say=None):
    """用固定基线 exe 实跑同名 .eko,看 stdout 是否逐字节等于 .expected。

    返回 (ok: bool, detail: str)。两个 GC 后端都必须复现。

    为什么不校验「内容对不对」:见模块文档「这两道闸不能做什么」第 1 条。
    本函数只回答「有没有程序能产出这份基线」。

    要拿到带归因的 kind（order / content / runtime / orphan）用
    `reproduce_verdict`。
    """
    ok, detail, _kind = reproduce_verdict(name, eko_bin)
    return ok, detail


# ═════════════════════════════════════════════════════════════════════
# 清单构建 / 读写
# ═════════════════════════════════════════════════════════════════════

def _entry_common(disk_row):
    """一条**新增登记**的公共字段,含 sha256。

    **只许真正的新增登记用这个**（磁盘有、清单无 —— 那种情况采信磁盘是对的）。
    已登记条目走 `carry_over_entry()`,那里 sha256 必须原样保留。
    2026-10-02 实测踩过：这里和 carry_over_entry 共用一个字段集,
    结果 `--amend` 一次就静默吞掉了另外 3 条不符项。
    """
    return {"sha256": disk_row[0], "bytes": disk_row[1], "lines": disk_row[3]}


def _entry_descriptive(disk_row):
    """纯描述信息：字节数 / 行数。

    这两个字段与「内容对不对」无关,刷新它们不构成「改基线」,
    所以**已登记条目**可以安全刷新。sha256 不在此列 —— 它就是基线本身。
    """
    return {"bytes": disk_row[1], "lines": disk_row[3]}


def carry_over_entry(olde, disk_row):
    """把一条旧登记搬进 v2 schema。**绝不改变 sha256**。

    `first_registered_sha256` 取旧条目自己的 `first_registered_sha256`；
    v1 条目没有这个字段，取它记录的 `sha256` —— 那是它当初登记的值，
    不是现在重新采信磁盘得到的值。

    **2026-10-02 实测踩过（静默数据丢失）**：本函数原来执行
    `e.update(_entry_common(disk_row))`，而 `_entry_common` 里带 `sha256`,
    于是「从磁盘重新采信」被无条件施加到**每一条**已登记条目上。
    `--update` 侥幸没事（闸 1 会先拒绝），但 `--amend` 没有这层闸 ——
    实测：4 条不符项里 `--amend` 其中 1 条，另外 3 条的 sha256 被静默改写，
    改完后 verify 报告「0 条不符」，而那 3 条既没被修订、也没有 reason/at。
    现在只刷新描述性字段,sha256 由调用方按「这条到底改没改」显式决定。
    """
    e = dict(olde)
    e.update(_entry_descriptive(disk_row))
    e.setdefault("first_registered_sha256", olde.get("sha256"))
    e.setdefault("registered_at", None)
    e.setdefault("amendments", [])
    e["amend_count"] = len(e["amendments"])
    return e


def build_manifest(disk, old=None, new_names=()):
    """按当前磁盘内容生成清单数据结构。

    参数:
      disk       磁盘扫描结果 {name: (sha256, nb, rb, lines)}
      old        旧清单（None = 从零重建）
      new_names  **只有这些名字**允许作为新增登记写进去。其余条目从 old 原样搬运。

    这个参数是闸 1 的实现:调用方必须先确认 new_names 里的每一份都过了复现闸,
    build_manifest 本身不会替调用方决定。
    """
    oldf = (old or {}).get("files", {})
    files = {}
    for name in sorted(disk):
        olde = oldf.get(name)
        if olde is not None:
            # 已登记：原样搬历史，只刷新 bytes/lines（这两个是纯描述信息）。
            files[name] = carry_over_entry(olde, disk[name])
        elif name in new_names:
            files[name] = dict(
                _entry_common(disk[name]),
                first_registered_sha256=disk[name][0],
                registered_at=now_iso(),
                amend_count=0,
                amendments=[],
            )
        # 既不在 new_names 又不在 oldf 的：调用方漏了。刻意不静默登记 ——
        # 「漏了就漏掉，下一轮 verify 会报未登记」比「悄悄写进去」安全。
    return {
        "manifest_version": MANIFEST_VERSION,
        "algorithm": ALGORITHM,
        "normalization": NORMALIZATION,
        "scope": "test/*.expected (非递归,与 ci_check.py discover() 同口径)",
        "hash_is_over": "CRLF→LF 归一后的字节,故与机器无关"
                        "(core.autocrlf / .gitattributes eol=lf 不会造成假 P0)",
        "append_only": "files[*].first_registered_sha256 永不改变;"
                       "files[*].amendments 只追加;"
                       "`--update` 不再能改已登记条目的 sha256(改哈希只能走 --amend)",
        "legit_change_flow": [
            "1. 改 .expected (或 gen_expected.py --force / mkexpected.py --force)",
            "2a. 新增基线(磁盘有清单无): python test\\verify_expected_manifest.py --update",
            "2b. 修订基线(清单有磁盘已改): python test\\verify_expected_manifest.py --amend <name> --reason \"<理由>\"",
            "3. 提交时同时包含 .expected 与本清单的改动",
        ],
        "update_command": "python test\\verify_expected_manifest.py --update   # 仅新增",
        "amend_command": "python test\\verify_expected_manifest.py --amend <name> --reason \"<理由>\"",
        "count": len(files),
        "files": files,
    }


def write_manifest(man):
    with open(MANIFEST, "w", encoding="utf-8", newline="\n") as f:
        json.dump(man, f, ensure_ascii=False, indent=2, sort_keys=False)
        f.write("\n")


def load_manifest():
    """读清单。返回 (man, err)。err 非 None 表示「无法校验」,一律 P0。"""
    if not os.path.exists(MANIFEST):
        return None, "清单文件不存在: %s（无法校验 ≠ 通过）" % MANIFEST
    try:
        with open(MANIFEST, "r", encoding="utf-8") as f:
            man = json.load(f)
    except (ValueError, OSError) as e:
        return None, "清单无法解析: %s（%s）" % (MANIFEST, e)
    if not isinstance(man, dict) or "files" not in man:
        return None, "清单结构非法: 缺少 files 字段"
    if man.get("algorithm") != ALGORITHM:
        return None, ("清单算法不符: 清单写的是 %r，本脚本只认 %r"
                      % (man.get("algorithm"), ALGORITHM))
    if not isinstance(man["files"], dict):
        return None, "清单结构非法: files 不是对象"
    return man, None


# ═════════════════════════════════════════════════════════════════════
# 闸 1：v2 不变量自检。verify 模式查它；被绕过时它兜底。
# ═════════════════════════════════════════════════════════════════════

def check_entry_invariants(name, e):
    """返回问题列表（空 = 通过）。

    这一组等式把「哈希只能经 --amend 变化」变成可检验的性质:
    有人直接编辑 JSON 把 sha256 换成新值,却没在 amendments 里留链,
    至少有一条对不上 → P0。
    """
    bad = []
    if "first_registered_sha256" not in e or "amendments" not in e:
        return []            # v1 条目,由 schema 检查统一报,不在这里重复
    first = e.get("first_registered_sha256")
    cur = e.get("sha256")
    ams = e.get("amendments")
    if not isinstance(ams, list):
        return ["amendments 不是数组（手工改坏了）"]
    if e.get("amend_count") != len(ams):
        bad.append("amend_count=%r 与 amendments 的实际长度 %d 不符"
                   % (e.get("amend_count"), len(ams)))
    for i, a in enumerate(ams):
        if not isinstance(a, dict):
            bad.append("amendments[%d] 不是对象" % i)
            continue
        if not (a.get("reason") or "").strip():
            bad.append("amendments[%d].reason 为空 —— 修订必须写理由" % i)
        if not (a.get("at") or "").strip():
            bad.append("amendments[%d].at 为空 —— 修订必须留时间戳" % i)
    if not ams:
        if cur != first:
            bad.append("sha256(%s…) 与 first_registered_sha256(%s…) 不同，"
                       "但 amendments 是空的 —— 有人手工改了清单绕过 --amend"
                       % ((cur or "?")[:12], (first or "?")[:12]))
    else:
        if ams[0].get("from") != first:
            bad.append("amendments[0].from(%s…) 不等于 first_registered_sha256(%s…) —— "
                       "修订链没有从首次登记接上"
                       % ((ams[0].get("from") or "?")[:12], (first or "?")[:12]))
        for i in range(len(ams) - 1):
            if ams[i].get("to") != ams[i + 1].get("from"):
                bad.append("amendments[%d].to(%s…) 与 amendments[%d].from(%s…) 断链"
                           % (i, (ams[i].get("to") or "?")[:12],
                              i + 1, (ams[i + 1].get("from") or "?")[:12]))
        if ams[-1].get("to") != cur:
            bad.append("amendments[-1].to(%s…) 不等于当前 sha256(%s…) —— "
                       "哈希变了但链尾没跟上"
                       % ((ams[-1].get("to") or "?")[:12], (cur or "?")[:12]))
    return bad


# ═════════════════════════════════════════════════════════════════════
# --update：只登记新增。**不改任何已登记条目的哈希。**
# ═════════════════════════════════════════════════════════════════════

def cmd_update(args, say):
    disk = scan_expected()
    old, err = load_manifest()
    oldf = (old or {}).get("files", {})

    unverified_new = [n for n in sorted(disk) if n not in oldf]
    changed, removed = [], []
    for n in sorted(disk):
        if n in oldf and oldf[n].get("sha256") != disk[n][0]:
            changed.append((n, oldf[n].get("sha256"), disk[n][0]))
    for n in sorted(oldf):
        if n not in disk:
            removed.append(n)

    say("原清单 %d 个 → 现磁盘 %d 个" % (len(oldf), len(disk)))
    if err:
        say("清单原状态: %s" % err)
    for n in removed:
        say("  移除 %-34s（磁盘上已不存在）" % n)
    # 循环变量刻意不叫 old/new —— `old` 在上面是整份旧清单,同名会把 build_manifest 的
    # 入参变成一个哈希字符串。踩过一次,别再踩。
    for cname, csha, dsha in changed:
        say("  改动 %-34s %s → %s" % (cname, (csha or "?")[:12], (dsha or "?")[:12]))

    # ── 闸 1：已登记且哈希不同的条目,这里一律不碰 ──
    if changed:
        say("")
        say("拒绝写入 —— 以下已登记条目的哈希与清单不同:")
        for cname, csha, dsha in changed:
            say("  %-34s 清单 %s → 磁盘 %s" % (cname, (csha or "?")[:12], (dsha or "?")[:12]))
        say("")
        say("`--update` 只登记新文件,不改已登记条目(append-only)。")
        say("要修订已有基线,改走:")
        for cname, csha, dsha in changed:
            say("  python test\\verify_expected_manifest.py --amend %s --reason \"<为什么这是对的>\"" % cname)
        say("")
        say("（`--amend` 会先用基线 exe 实跑复现,复现不了也拒绝写入。）")
        return 2

    # ── 闸 2：新增的每一份都必须能被基线 exe 复现 ──
    verified = []
    if unverified_new:
        say("")
        say("待登记的新增 %d 个,逐个用基线 exe 复现:" % len(unverified_new))
        say("  exe: %s" % disp_rel(EKO))
        for n in unverified_new:
            ok, detail = reproduce_expected(n, say=say)
            say("  [%s] %-34s %s" % ("OK  " if ok else "拒绝", n, detail))
            if ok:
                verified.append(n)

    if not verified and unverified_new:
        say("")
        say("拒绝写入：没有任何新增项通过复现闸。清单未改动。")
        return 2

    man = build_manifest(disk, old, verified)

    if args.dry_run:
        say("")
        say("--dry-run：以上均为将要发生的变更，**未写盘**。")
        return 0

    # ── 闸 3（2026-10-02 新增）：显式人工确认 ─────────────────────────────
    #
    # 位置在**复现闸之后、写盘之前** —— 不是在最前面。理由：确认必须针对
    # **最终名单**，也就是「真的通过了复现的那些」。放在最前面的话，人确认的
    # 是一份还没验证的意向清单，中间还会被复现闸改掉 —— 确认就名不副实了。
    #
    # 为什么这条有必要：闸 1/闸 2 管的是「准不准」，管不了「该不该现在做」。
    # 闸 2 只证明「这些基线能被基线 exe 逐字节复现」，它**无法证明**这个基线
    # 是人审过的。而「未审基线」正是这个机制要长期保留标记的东西 ——
    # 一旦有人顺手跑一次 `--update` 把它们全登记了，17 条「还没人审」就永久
    # 变成 89 条「和老的没两样」，那个标记不可恢复。所以把「确认」也变成
    # 一个需要主动敲字的动作。
    #
    # **不给 `--yes` 之外的自动化通道**：非交互式（CI / 流水线）下没有 tty，
    # 于是 `--update` 直接拒绝。这是有意的 —— 流水线里批量登记基线这件事
    # 本身就不该是顺手能做的。真要批量，正确做法是先 `--dry-run` 人工看名单。
    if verified or removed:
        if not args.yes:
            say("")
            say("=" * 72)
            say("闸 3：需要显式人工确认才会写盘。")
            say("=" * 72)
            say("将要登记 %d 个 / 移除 %d 个僵尸条目。确认名单无误后重跑："
                % (len(verified), len(removed)))
            for n in verified:
                say("  + %s" % n)
            for n in removed:
                say("  - %s" % n)
            say("")
            if sys.stdin.isatty():
                try:
                    ans = input("确认请输入 UPDATE（其它任何输入都取消）: ")
                except (EOFError, KeyboardInterrupt):
                    ans = ""
                if ans.strip() != "UPDATE":
                    say("")
                    say("未收到 UPDATE（或输入被中断）。清单未改动。")
                    return 2
            else:
                say("当前 stdin 不是交互式终端，无法征求确认 -> 拒绝执行。")
                say("")
                say("这是有意的：非交互场景下的 --update 应该是「跑不通」的，")
                say("因为它登记的是「已被人审过的真相」，而自动化跑不了「审」。")
                say("")
                say("人工看完名单后重跑：")
                say("  python test\\verify_expected_manifest.py --update --yes")
                say("")
                say("只想看会发生什么、绝不写盘：")
                say("  python test\\verify_expected_manifest.py --update --dry-run")
                return 2

    if verified or removed:
        write_manifest(man)
        say("")
        say("已登记 %d 个新文件，移除 %d 个僵尸条目。"
            "已登记条目的 sha256 一个字节都没动。" % (len(verified), len(removed)))
    else:
        say("")
        say("无需变更。")
    say("提醒：本命令只写清单，不碰任何 .expected。")
    if old is not None and old.get("manifest_version", SCHEMA_WITHOUT_HISTORY) < MANIFEST_VERSION:
        say("清单已从 schema v%d 升级到 v%d（first_registered_sha256 取的是"
            "旧条目自己记的值，不是重新采信磁盘）。"
            % (old.get("manifest_version", SCHEMA_WITHOUT_HISTORY), MANIFEST_VERSION))
    return 0


# ═════════════════════════════════════════════════════════════════════
# --amend：修订已登记基线。复现闸 + 理由 + 追加历史。
# ═════════════════════════════════════════════════════════════════════

def cmd_amend(args, say):
    name = args.amend
    if not name.endswith(".expected"):
        name = name + ".expected"

    reason = (args.reason or "").strip()
    if len(reason) < MIN_REASON_CHARS:
        say("拒绝：`--reason` 至少 %d 个字（当前 %d 个）。"
            "修订理由是这个机制里唯一不能自动生成的东西 —— "
            "写不出来通常意味着这次修订还没想清楚。"
            % (MIN_REASON_CHARS, len(reason)))
        return 2
    if reason.lower() in PLACEHOLDER_REASONS:
        say("拒绝：`--reason` 是占位词（%r），不含任何信息。" % reason)
        return 2

    old, err = load_manifest()
    if err:
        say("拒绝：%s" % err)
        return 2

    disk = scan_expected()
    oldf = old.get("files", {})
    if name not in disk:
        say("拒绝：磁盘上没有 %s。新增基线请用 `--update`，不要用 `--amend`。" % name)
        return 2
    if name not in oldf:
        say("拒绝：%s 还不在清单里（未登记）。新增基线请用 `--update`。" % name)
        return 2

    old_sha = oldf[name].get("sha256")
    new_sha = disk[name][0]
    if old_sha == new_sha:
        say("%s 的清单哈希与磁盘一致，无需修订。" % name)
        return 0

    say("修订 %s" % name)
    say("  from %s" % old_sha)
    say("  to   %s" % new_sha)
    say("  reason: %s" % reason)
    say("")
    say("闸 2：用基线 exe 复现（两个后端都要逐字节相同）")
    say("  exe: %s" % disp_rel(EKO))
    ok, detail = reproduce_expected(name, say=say)
    say("  [%s] %s" % ("OK  " if ok else "拒绝", detail))
    if not ok:
        say("")
        say("拒绝写入。清单未改动。")
        say("如果这份 .expected 确实是对的（程序当前跑不出它），那问题在程序侧，")
        say("不在基线侧 —— 别用 --amend 把它按下去。")
        return 2

    entry = carry_over_entry(oldf[name], disk[name])
    # carry_over_entry 现在只刷 bytes/lines；**sha256 必须由本命令显式改** ——
    # 因为「这条被修订了、所以它的基线要更新」是本命令**唯一**被授权的改动。
    entry["sha256"] = new_sha
    # first_registered_sha256 与 amendments 原样保留。
    entry["amendments"] = list(entry.get("amendments", [])) + [{
        "from": entry["first_registered_sha256"],
        "to": new_sha,
        "at": now_iso(),
        "reason": reason,
    }]
    entry["amend_count"] = len(entry["amendments"])
    if args.verify_ekoc:
        entry["verified_by"] = {
            "ekoc_sha256": sha256_file(args.verify_ekoc),
            "gc_modes": list(REPRO_GC_MODES),
        }

    man = build_manifest(disk, old, ())
    man["files"][name] = entry
    man["count"] = len(man["files"])

    # ── 闸 4（2026-10-02 新增）：本命令只许改它被指定的那一条 ─────────────
    #
    # 结构上 carry_over_entry 已经不碰 sha256 了,这里再从**输出**侧复核一遍：
    # 任何一个**不是**本次目标的条目,其 sha256 相对本次读进来的旧清单发生变化，
    # 就拒绝写盘。
    #
    # 为什么不只靠结构保证就够：这道闸是「万一将来有人又动了 carry_over_entry
    # 或 build_manifest」的唯一拦阻 —— 而那个「万一」正是本缺陷当初发生的方式
    # （一个字段集被两处共用,改一处就波及全部 89 条）。既然上一次就是这么漏的,
    # 就不该只靠同一个人的同一个判断力再保证一次。
    collateral = sorted(
        n for n, e in man["files"].items()
        if n != name and e.get("sha256") != (oldf.get(n) or {}).get("sha256")
    )
    if collateral:
        say("")
        say("拒绝写入 —— 本次修订会连带改动 %d 个**未被指定**的条目:"
            % len(collateral))
        for n in collateral:
            say("  %-38s 旧 %s -> 将写入 %s"
                % (n, ((oldf.get(n) or {}).get("sha256") or "?")[:12],
                   (man["files"][n].get("sha256") or "?")[:12]))
        say("")
        say("`--amend` 只修订它被指定的那一条,一个字节都不许碰其它条目。")
        say("其余条目必须**逐条、显式**地修订,每条一次命令、一条理由。")
        say("清单未改动。")
        return 2

    if args.dry_run:
        say("")
        say("--dry-run：以上均为将要发生的变更，**未写盘**。")
        return 0

    write_manifest(man)
    say("")
    say("已追加修订记录。first_registered_sha256 保持 %s 不变。"
        % (entry["first_registered_sha256"] or "?")[:12])
    say("提交时必须同时包含 %s 与本清单的改动。" % name)
    return 0


def main():
    ap = argparse.ArgumentParser(
        description="校验 test/.expected-manifest.json 与磁盘上的 .expected 是否一致"
                    "（B04 §4.3 防线 2 / 收口清单 E16）")
    ap.add_argument("--update", action="store_true",
                    help="登记**新**文件（磁盘有、清单无）。不改已登记条目，不删条目")
    ap.add_argument("--amend", metavar="NAME", default=None,
                    help="修订一个已登记基线：先用基线 exe 复现，再追加 {from,to,at,reason}")
    ap.add_argument("--reason", default=None,
                    help="配合 --amend：为什么这次修订是对的（≥%d 字，不能是占位词）"
                         % MIN_REASON_CHARS)
    ap.add_argument("--verify-ekoc", metavar="EXE", default=None,
                    help="配合 --amend：额外把该 exe 的 sha256 记进 verified_by")
    ap.add_argument("--dry-run", action="store_true",
                    help="只打印将要发生的变更，不写盘")
    ap.add_argument("--yes", action="store_true",
                    help="配合 --update：确认「上面这份名单我审过了」。"
                         "没有它时，交互式终端会要求你手输 UPDATE，"
                         "非交互式（CI）直接拒绝执行")
    ap.add_argument("--stale-strict", action="store_true",
                    help="把「.expected 比 .eko 旧」的每一条都报成 P1 finding"
                         "（进 ci_check 的框架层问题清单，但仍不影响退出码）")
    ap.add_argument("--stale-top", type=int, default=15,
                    help="过期清单默认显示前 N 条（默认 15）")
    ap.add_argument("--reproduce-all", action="store_true",
                    help="用基线 exe 把**每一份已登记基线**实跑一遍，逐字节对比"
                         "（两个 GC 模式都跑）。这才是「基线还成不成立」的硬判据，"
                         "完全不看 mtime。慢：约 2× 全部用例，所以默认不开")
    ap.add_argument("--reproduce-retries", type=int, default=3,
                    help="**内容**失配时再重试几次，用来区分「真的坏了」和"
                         "「这个用例本身不确定」（默认 3）。"
                         "「顺序失配」不需要重试 —— 一次比较就能定性。"
                         "设 0 会让不稳定基线随机报出 P0")
    ap.add_argument("--json", action="store_true", help="额外产出机器可读结果")
    ap.add_argument("--out", default=None, help="报告副本写入路径（UTF-8 / LF）")
    args = ap.parse_args()

    lines = []

    def say(msg=""):
        print(msg)
        lines.append(msg)

    if args.amend and args.update:
        sys.exit("`--update` 与 `--amend` 不能同时用：前者只登记新文件，后者只修订已登记条目。")
    if args.amend:
        return cmd_amend(args, say)
    if args.update:
        return cmd_update(args, say)
    if args.reason and not args.amend:
        say("`--reason` 只在 `--amend` 下有意义，已忽略。")

    say(SEP)
    say("ekolang .expected 哈希清单校验（B04 §4.3 防线 2 / E16）")
    say(SEP)

    man, err = load_manifest()
    findings = []          # (级别, 消息)

    disk = scan_expected()
    say("清单:                  %s" % disp_rel(MANIFEST))
    say("口径:                  test/*.expected 非递归（与 ci_check.py discover() 一致）")
    say("算法:                  %s over %s 归一后的字节" % (ALGORITHM, NORMALIZATION))
    say("")

    if err:
        findings.append(("P0", err))
        say("框架层问题:")
        say("  [P0] %s" % err)
        say("")
        say(SEP)
        say("退出码 2 —— 框架层问题（清单不可用）")
        say(SEP)
        return 2

    reg = man["files"]
    ver = man.get("manifest_version", SCHEMA_WITHOUT_HISTORY)

    # ── 0. schema 版本 ──
    say("清单 schema:            v%d（v2 起才有 append-only 修订历史）" % ver)
    if ver < MANIFEST_VERSION:
        n_v1 = sum(1 for e in reg.values()
                   if "first_registered_sha256" not in e or "amendments" not in e)
        findings.append(("P0",
                         "清单是 schema v%d，没有 first_registered_sha256 / amendments —— "
                         "闸 1 未生效：`--update` 仍能覆盖历史哈希（%d 条登记受影响）。"
                         "跑一次 `--update` 会把哈希未变的条目就地升级"
                         % (ver, n_v1)))
        say("  [P0] schema v%d：%d 条登记没有修订历史，闸 1 未生效"
            % (ver, n_v1))
    else:
        say("")
    say("")

    # ── 1. 逐个重算哈希并比对 ──
    mismatched, ok = [], 0
    for name in sorted(disk):
        entry = reg.get(name)
        if entry is None:
            continue                      # 归到第 2 类
        got = disk[name][0]
        want = entry.get("sha256")
        if got == want:
            ok += 1
        else:
            mismatched.append((name, want, got, disk[name][1], disk[name][2]))
    for name, want, got, nb, rb in mismatched:
        msg = ("%s 哈希不符 —— **golden 被改动了**。清单 %s，现磁盘 %s"
               % (name, (want or "?")[:12], got[:12]))
        if rb != nb:
            msg += "（磁盘 %d 字节 / 归一后 %d 字节，差值 %d 来自 CRLF，非内容差异）" \
                   % (rb, nb, rb - nb)
        msg += "  → 修订走: --amend %s --reason \"...\"" % name
        findings.append(("P0", msg))

    # ── 2. 磁盘上有、清单里没有 ──
    unregistered = sorted(n for n in disk if n not in reg)
    for name in unregistered:
        findings.append(("P0", "%s 在磁盘上但不在清单里 —— 带了新基线却没登记，"
                              "清单从此漏盯它。请 --update 登记（会先过复现闸）" % name))

    # ── 3. 清单里有、磁盘上没有 ──
    stale = sorted(n for n in reg if n not in disk)
    for name in stale:
        findings.append(("P0", "%s 在清单里但磁盘上已不存在 —— 僵尸条目，"
                              "请确认是用例被删/被改名，并 --update 同步移除" % name))

    # ── 4. 孤儿基线 + 无 golden 用例（事实，从目录扫描）──
    all_eko, gated, no_golden, orphan = discover()
    for name in orphan:
        findings.append(("P0", "%s 没有同名 .eko —— 没有任何 runner 会比对它，"
                              "是一份永不生效的基线" % name))

    # ── 4b. 无基线豁免核对（双向：少了红，多了也红）──
    unexempted, dead_ex, ex_problems, ex_lines = check_exemptions(no_golden, disk)
    for p in ex_problems:
        findings.append(("P0", p))
    for name in unexempted:
        findings.append(("P0", "%s 有 .eko 没有 .expected，且**不在豁免表里** —— "
                              "要么补基线（--update），要么在 %s 里写明它为什么"
                              "本来就该没有基线" % (name, disp_rel(EXEMPTIONS))))

    # ── 5. v2 条目不变量（闸 1 的兜底）──
    inv_bad = []
    for name in sorted(reg):
        for p in check_entry_invariants(name, reg[name]):
            inv_bad.append((name, p))
            findings.append(("P0", "%s 清单条目自相矛盾：%s" % (name, p)))

    amended = sorted(n for n in reg
                     if isinstance(reg[n].get("amendments"), list) and reg[n]["amendments"])

    say("哈希比对:              %d / %d 一致" % (ok, len(disk)))
    say("不一致:                %d" % len(mismatched))
    say("未登记（磁盘有清单无）:%d" % len(unregistered))
    say("僵尸条目（清单有磁盘无）:%d" % len(stale))
    say("孤儿基线（有 .expected 无 .eko）: %d" % len(orphan))
    for ln in ex_lines:
        say(ln)
    say("无基线豁免后仍未豁免:  %d" % len(unexempted))
    say("失效豁免（该删）:      %d" % len(dead_ex))
    say("清单条目不变量被破坏:  %d" % len(inv_bad))
    say("有修订历史（amended）: %d" % len(amended))
    say("")

    # ── 只报事实、不定 P0 的那两类 ──
    if unregistered:
        say("未登记的 .expected（加了基线但没登记清单）:")
        for name in unregistered:
            say("  · %s" % name)
        say("  → 处置: python test\\verify_expected_manifest.py --update")
        say("")
    if amended:
        say("有修订历史的基线（审查时看 reason 与 first_registered_sha256）:")
        for name in amended:
            e = reg[name]
            say("  · %-34s 首次登记 %s… 修订 %d 次，最后理由: %s"
                % (name, (e.get("first_registered_sha256") or "?")[:12],
                   len(e["amendments"]), e["amendments"][-1].get("reason", "?")))
        say("")
    if mismatched:
        say("哈希不符的基线（改哈希只能走 --amend，会留 from/to/at/reason）:")
        for name, want, got, _nb, _rb in mismatched:
            say("  · %-34s 清单 %s… 磁盘 %s…" % (name, (want or "?")[:12], got[:12]))
        say("")

    say("─" * 74)
    say("以下只报事实，不影响退出码（所有权在 ci_check.py 的 no_golden）:")
    say("  .expected 总数        %d" % len(disk))
    say("  .eko 总数             %d" % len(all_eko))
    say("  有基线（进门禁）      %d" % len(gated))
    say("  有 .eko 无 .expected  %d  ← 这些从不被任何 runner 跑到" % len(no_golden))
    nogc_ng = [f for f in no_golden if f.startswith("nogc_")]
    if nogc_ng:
        say("  其中 nogc_* 无基线   %d:" % len(nogc_ng))
        for f in nogc_ng:
            say("      · %s" % f)
        say("    注: nogc_lifetime_* 把预期写在注释里却没有 .expected，")
        say("        「注释里的预期」不构成基线 —— 没有任何东西会比对它。")

    # ── 过期嫌疑（2026-10-02 新增）─────────────────────────────────────────
    #
    # 起因：`.expected` 比 `.eko` 旧的配对，此前**没有任何工具报**。清单口径
    # 只比哈希，哈希不变说明「.expected 没被改过」，但**完全看不出「.eko 改过
    # 而 .expected 没跟着重生成」** —— 于是「MATCH 是运气，不是防线」。
    #
    # ⚠ 这个信号是**工作副本局部**的，权重必须说清楚，否则会变成假警报源：
    #
    #   · git **不保存 mtime**。全新 clone 里所有文件的 mtime 都接近 checkout
    #     时刻，于是本节会报「0 个过期」，而基线照样可能是不对的。
    #   · 一次批量拷贝 / 批量 touch 会把所有 `.eko` 一起刷新，造成成片的假阳性。
    #     本仓库实测：`test_defer.expected` 落后 652 分钟，但它的 `.eko`
    #     mtime 是 09-29 10:43 —— 和一整批文件同一时刻，是批量操作的痕迹，
    #     不是「有人改了这个用例」。
    #
    # 所以它只作**分诊提示**（哪些配对值得人先看一眼），默认**不进 findings、
    # 不影响退出码**。真正硬的判据是复现闸：`--reproduce-all` 会用基线 exe
    # 把每一份已登记基线实跑一遍对比逐字节，完全不依赖 mtime。
    stale = scan_stale()
    say("  过期嫌疑（.expected 比 .eko 旧）%d / %d 配对" % (len(stale), len(gated)))
    if stale:
        say("    ⚠ 分诊提示，不是证据：git 不保存 mtime（全新 clone 会报 0 个），")
        say("      批量拷贝也会造成成片假阳性。默认不影响退出码。")
        say("      要硬的判据用 --reproduce-all；要把这条报进门禁用 --stale-strict。")
        for name, lag in stale[:args.stale_top]:
            say("      · %-42s 落后 %.1f 分钟%s"
                % (name, lag / 60.0, "  [已登记]" if name in reg else "  [未登记]"))
        if len(stale) > args.stale_top:
            say("      …… 另有 %d 个，用 --stale-top N 调整显示条数"
                % (len(stale) - args.stale_top))
        for name, _lag in stale:
            if args.stale_strict:
                findings.append(("P1", "过期嫌疑：%s 的 .expected 比 .eko 旧，"
                                       "基线可能没跟着重新生成（mtime 只是提示，"
                                       "用 --reproduce-all 确认）" % name))
    say(RULE)

    # ── --reproduce-all：不看 mtime 的硬判据 ────────────────────────────────
    #
    # 上面那段 mtime 只能说「谁值得先看一眼」。这一段才是「基线还成不成立」：
    # 用基线 exe 把每份已登记基线对应的 .eko 实跑一遍，两个 GC 模式都跑，
    # 逐字节对比。**不依赖任何时间戳**，所以 clone 到哪儿结论都一样。
    #
    # 为什么默认不开：它要跑 2N 次 VM（N = 已登记基线数，本轮 89+ 量级）。
    # 慢是刻意的 —— 这不是「顺手加上」的那类检查，代价必须显式承担。
    # 实测口径与已知结果见 doc/b04-E7-align-probe.md 的「闸 2 验收」一节。
    if args.reproduce_all:
        targets = [n for n in sorted(reg) if n in disk]
        say("=" * 74)
        say("全量复现闸：对 %d 份已登记基线逐个实跑（--gc=none + --gc=mark-sweep）"
            % len(targets))
        say("  exe: %s" % disp_rel(EKO))
        say("=" * 74)
        n_ok = 0
        bad = []        # kind == content：内容真的失配 -> P0
        order = []      # kind == order  ：行集合相同、顺序不同 -> P1
        other = []      # kind == runtime/orphan：跑不起来 -> P0（查不了 ≠ 通过）
        for i, name in enumerate(targets, 1):
            ok, detail, kind = reproduce_verdict(name)
            if ok:
                n_ok += 1
            elif kind == "order":
                order.append((name, detail))
            elif kind == "content":
                # 内容失配可能是「真坏了」，也可能是**这个用例本身不确定**
                # （顺序之外的不确定性，比如时间/随机数/只差几行）。所以
                # 先按 --reproduce-retries 重试若干次再定性：
                #   重试中任何一次通过 -> 归入「不稳定」（P1）
                #   全部失败           -> 归入「确定性内容失配」（P0）
                unstable = False
                for _ in range(args.reproduce_retries):
                    ok2, _d2, _k2 = reproduce_verdict(name)
                    if ok2 or _k2 == "order":
                        unstable = True
                        break
                if unstable:
                    order.append((name, detail + "（重试 %d 次中有一次通过 → "
                                               "判定为不稳定，非确定性失配）"
                                          % args.reproduce_retries))
                else:
                    bad.append((name, detail))
            else:
                other.append((name, detail))
            if i % 20 == 0 or i == len(targets):
                say("  进度 %d/%d   通过 %d   内容失配 %d   顺序/不稳定 %d   跑不起来 %d"
                    % (i, len(targets), n_ok, len(bad), len(order), len(other)))
        say("")
        say("复现结果: %d / %d 逐字节复现" % (n_ok, len(targets)))
        for name, detail in bad:
            say("  [不通过·内容失配]   %-30s %s" % (name, detail[:96]))
        for name, detail in order:
            say("  [顺序/不稳定]      %-30s %s" % (name, detail[:96]))
        for name, detail in other:
            say("  [跑不起来]         %-30s %s" % (name, detail[:96]))
        if order:
            say("")
            say("这 %d 份基线不是「内容错了」，而是**同一输入两次跑出不同字节**"
                % len(order))
            say("（行集合相同、顺序不同 = 并发交错；重试能过 = 其它不确定性）。")
            say("  处置方向：让输出与顺序无关（例如按 worker id 排序后再打印），")
            say("  **不是**重新登记基线 —— 把某一次交错录成黄金，等于把随机性固化。")
            say("  列为 P1：它要修，但它不构成「基线被篡改」，不能和内容失配混为一谈。")
            say("  （本仓库当前已知：test_goroutine。实测不复现率 --gc=none 11/30、")
            say("    --gc=mark-sweep 12/30，是 5 个 goroutine 的完成顺序。）")
            for name, detail in order:
                findings.append(("P1", "基线不稳定：%s —— %s"
                                       "处置是让输出确定，不是重新登记基线"
                                       % (name, detail[:130])))
        if bad:
            say("")
            say("这 %d 份基线在基线 exe 下**重试 %d 次仍然内容失配**。可能是："
                % (len(bad), args.reproduce_retries))
            say("  (a) 用例改过而基线没重生成（看上面 mtime 只是提示，以这里为准）")
            say("  (c) 基线 exe 已经过期，产出与现在的源码不一致")
            say("两种都不是「改基线让它对上」能解决的 —— 先分清是哪一种。")
            for name, detail in bad:
                findings.append(("P0", "基线复现失败（内容失配，重试 %d 次仍失败）："
                                      "%s —— %s"
                                      % (args.reproduce_retries, name, detail[:150])))
        if other:
            say("")
            say("这 %d 份基线**跑不起来**（程序失败 / 超时 / 没有同名 .eko）。"
                % len(other))
            say("  「查不了」不等于「通过」，所以仍按 P0 记。")
            for name, detail in other:
                findings.append(("P0", "基线无法判定：%s —— %s"
                                      % (name, detail[:150])))
        say(RULE)

    for name, want, got, nb, rb in mismatched:
        findings.append(("P0", "明细 %s: 清单 %s ≠ 现磁盘 %s"
                              % (name, (want or "?")[:16], got[:16])))

    say(RULE)
    if findings:
        say("框架层问题 (%d)" % len(findings))
        say(RULE)
        for lv, msg in findings:
            say("  [%s] %s" % (lv, msg))
    else:
        say("框架层问题: 无")
    say("")

    hard = any(lv == "P0" for lv, _ in findings)
    code = 2 if hard else 0
    say(SEP)
    say("退出码 %d —— %s" % (code, {0: "全部一致", 2: "框架层问题（golden 清单不自洽）"}[code]))
    say(SEP)

    if args.out:
        try:
            d = os.path.dirname(os.path.abspath(args.out))
            os.makedirs(d, exist_ok=True)
            with open(args.out, "w", encoding="utf-8", newline="\n") as f:
                f.write("\n".join(lines) + "\n")
            say("权威副本: %s" % args.out)
        except OSError as e:
            print("（报告副本写入失败：%s）" % e, file=sys.stderr)

    if args.json:
        try:
            p = (os.path.splitext(args.out)[0] + ".json") if args.out \
                else os.path.join(ROOT, "build", "agent-ci", "expected-manifest.json")
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, "w", encoding="utf-8", newline="\n") as f:
                json.dump({
                    "findings": findings,
                    "exit": code,
                    "expected_total": len(disk),
                    "hash_ok": ok,
                    "mismatched": [m[0] for m in mismatched],
                    "unregistered": unregistered,
                    "stale": stale,
                    "orphan": orphan,
                    "invariant_broken": [n for n, _ in inv_bad],
                    "amended": amended,
                    "no_golden": no_golden,
                    "gated": gated,
                    "schema_version": ver,
                }, f, ensure_ascii=False, indent=2)
            say("机器可读: %s" % p)
        except OSError as e:
            print("（JSON 写入失败：%s）" % e, file=sys.stderr)

    return code


if __name__ == "__main__":
    sys.exit(main())