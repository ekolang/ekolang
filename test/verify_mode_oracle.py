#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""`nogc_mode_oracle` 的模式判据 —— 收口清单 E6。

── 这个文件为什么存在 ──────────────────────────────────────────────

`nogc_mode_oracle.eko` 是 4 格矩阵（方案 §4.1）里「某个用例真的跑在指定
后端上」这个断言的**唯一载体**。但它的 stdout 只有两行常量：

    oracle_last 10 1 10
    ORACLE_OK

这两行在两种后端下**逐字节相同**（实测），所以 `.expected` 结构上**抓不住**
「跑在哪个后端」这个前提 —— 也不该指望它抓：stdout 相同这件事本身既可能是
「两个后端等价」也可能是「arena 压根没跑到」，stdout 层面永远分不开。

本文件因此**独占**后端判据：跑两次（`--gc=none` / `--gc=mark-sweep`），
解析 `--gc-stats` 的统计块，断言 `collections` 符合预期。方案 §4.2 说统计块
打在 stderr，**那是错的**：`Interpreter.hpp:960-964` 用 `std::cout`，
本轮实测 stderr 为 0 字节（E6 报告 §1）。

── 悬崖：为什么「分配量」必须被断言，而不是被假定 ──────────────────

E6 的核心结论：`collections` 判据**只在分配量够大时才有区分度**。
分配量小时两种后端的统计块**逐字节相同**，判据恒为真 ⇒ 绿灯什么也没证明。

实测悬崖（E6 报告 §2，`ekoc.exe` sha256 1992e8cc…0fcf79）：

    churn(2569)  --gc=none: collections=0  |  --gc=mark-sweep: collections=0   无区分度
    churn(2570)  --gc=none: collections=0  |  --gc=mark-sweep: collections=1   有区分度

机制（`[分析]` HeapGC.hpp:424/184/356-358）：mark-sweep 的
`DEFAULT_THRESHOLD = 1024*1024`，触发条件是 `bytes_allocated_ + size >
next_gc_threshold_`；回收后阈值被重置成 `bytes_allocated_ * 2` 但又被夹回
1 MiB，所以阈值**不长**，回收次数 ≈ 总分配量 / 1 MiB。本探针每轮 408 字节
⇒ 悬崖正好落在 `408n + 120 > 1048576` ⇒ `n >= 2570`。

所以本文件**不信任** `.eko` 里写的那个 `churn(30000)`：它把分配量当常量，
而常量可以被下一个人改小。下面的 `PRECONDITION_MIN_CHURN` 是实测下界，
`check_precondition()` 在每次运行时**重新实测**它 —— 分配量掉到悬崖以下时
本文件**必须变红**，并明确说「分配量不足，探针无区分度」，而不是静默通过。

── 变异验证（派单纪律：判据必须证明自己抓得住错）──────────────────

本文件自带 `--self-test`：在**临时副本**上把分配量改到悬崖以下，确认
判据变红；再把 stdout 改坏，确认 `.expected` 变红。副本一律建在
tempfile.mkdtemp 里，`finally` 清理，**从不写仓库里的语料**。

用法::

    python test\\verify_mode_oracle.py              # 跑判据
    python test\\verify_mode_oracle.py --self-test  # 再跑变异验证
    python test\\verify_mode_oracle.py --eko <path> # 指定 exe

退出码 0 = 全部符合断言；1 = 有断言失败；2 = 环境/用法问题。
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))

# EKO_BIN 可覆盖编译器路径。默认指向 build/baseline/ekoc.exe（旁边有 3 个
# MinGW DLL，跑它不需要改 PATH）—— interpreter\ekoc.exe 旁边的 DLL 数实测为 0，
# 直接跑会 0xC0000135（收口清单 E5）。
EKO = (os.environ.get("EKO_BIN")
       or os.path.join(ROOT, "build", "baseline", "ekoc.exe"))

CASE = os.path.join(HERE, "nogc_mode_oracle.eko")
EXPECTED = os.path.join(HERE, "nogc_mode_oracle.expected")

TIMEOUT_VM = 60
LAUNCH_FAILED = 4294967295  # Windows「子进程根本没被启动起来」的标准返回值

STATS_MARKER = "=== GC Stats ==="

# 语料里写死的分配量。**只用于改写副本**，判据不依赖它（见 check_precondition）。
CORPUS_CHURN = 30000

# 实测悬崖下界：低于它两种后端的 collections 相同 ⇒ 判据无区分度。
# 这不是从方案抄的，是 E6 报告 §2 实测出来的（2569 无 / 2570 有）。
PRECONDITION_MIN_CHURN = 2570

# 悬崖位置容差。判据不钉死 collections 的具体值（它随 GC 实现演进而变），
# 只钉「两个后端必须不同」+「none 恒为 0」+「悬崖下界仍然成立」。
# 留 2 倍余量是为了容忍 GC 阈值将来被合法调整；一旦有人动了阈值让悬崖
# 抬高到 2 倍以上，这里会红并要求重新实测，而不是悄悄放过。
PRECONDITION_SLACK = 2

# 基线 exe 的已知 sha256。跑前跑后各算一次，不一致直接 exit 2
# （方案 §3.3 约束 3：并发 session 换 exe 会让整轮结论作废）。
BASELINE_SHA256 = "1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79"


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def norm(s):
    return s.replace("\r\n", "\n").replace("\r", "\n")


def strip_stats(text):
    """摘掉 `=== GC Stats ===` 及其后整段（统计块混在 stdout 里）。"""
    i = (text or "").find(STATS_MARKER)
    return text if i < 0 else text[:i]


def parse_stats(text):
    """解析 `--gc-stats` 统计块。**任何一个键缺失就返回 None**。

    刻意不返回部分结果、不返回 0：E6 报告 §3 记录了本线在探索阶段被这个
    坑咬过一次 —— 正则没匹配上时若默认成 0，「解析失败」会被读成
    「arena 没回收」，判据**静默通过**。缺失必须显式暴露。
    """
    out = {}
    for key in ("collections", "objects_alive", "bytes_freed",
                "bytes_allocated"):
        m = re.search(r"^[ \t]*%s[ \t]*:[ \t]*(\d+)[ \t]*$" % key,
                      text or "", re.M)
        if not m:
            return None
        out[key] = int(m.group(1))
    return out


def run(path, gc_mode, stats=True):
    """跑一次。返回 (rc, stdout, stderr)。

    `stats=True` 与 golden 比对**必须**分开调用：统计块混在 stdout 里，
    拿去和 `.expected` 比会得到一个看起来像「程序输出变了」的假失败。
    """
    args = [EKO, "--gc=" + gc_mode, "--no-cache"]
    if stats:
        args.append("--gc-stats")
    args.append(path)
    last = None
    for attempt in (1, 2):
        try:
            r = subprocess.run(args, capture_output=True, text=True,
                               encoding="utf-8", errors="replace",
                               timeout=TIMEOUT_VM, cwd=ROOT)
        except subprocess.TimeoutExpired:
            return "TIMEOUT", "<hung>", ""
        if r.returncode != LAUNCH_FAILED:
            return r.returncode, r.stdout, r.stderr
        last = (r.returncode, r.stdout, r.stderr)
        if attempt == 1:
            print("  [retry] %s: 首次 rc=%d（子进程未能启动），重试"
                  % (os.path.basename(path), LAUNCH_FAILED), file=sys.stderr)
    return last


class Fail(Exception):
    """断言失败。message 里必须说清「哪条前提不成立」，不能只说 FAIL。"""


def measure(path, label):
    """跑两个后端，返回 {'none': stats, 'mark-sweep': stats, 'raw': {...}}。"""
    raw = {}
    for gc in ("none", "mark-sweep"):
        rc, out, err = run(path, gc)
        if rc != 0:
            raise Fail("%s: --gc=%s 跑失败 rc=%r\n    stdout=%r\n    stderr=%r"
                       % (label, gc, rc, out[:300], err[:300]))
        s = parse_stats(out)
        if s is None:
            raise Fail(
                "%s: --gc=%s 的 stdout 里解析不出统计块。\n"
                "    这**不是**「collections=0」，是解析失败 —— 绝不能当成通过。\n"
                "    stdout=%r" % (label, gc, out[:300]))
        s["_stdout"] = out
        s["_stderr"] = err
        raw[gc] = s
    return raw


# ── 断言 1：两个后端必须有区分度（守住前提本身）────────────────────
def check_precondition(m, label, min_churn=PRECONDITION_MIN_CHURN):
    """分配量必须大到两种后端的 `collections` 不同。

    这是本文件存在的**唯一理由**。分配量掉到悬崖以下时两种后端统计块
    逐字节相同，上面那条判据恒为真 ⇒ 判据形同虚设。这里让它**红**。
    """
    cn, cm = m["none"]["collections"], m["mark-sweep"]["collections"]
    if cn == cm:
        raise Fail(
            "%s: 分配量不足，探针无区分度。\n"
            "    实测 --gc=none collections=%d，--gc=mark-sweep collections=%d\n"
            "    （两者相同 ⇒ 统计块逐字节相同 ⇒ 后端判据恒为真，什么也没证明）\n"
            "    实测悬崖: churn(%d) 无区分度 / churn(%d) 有区分度\n"
            "    当前语料要求 churn(n >= %d)。请调大 nogc_mode_oracle.eko 里的\n"
            "    分配量，不要放宽本条断言 —— 放宽它等于把探针变回一个假绿灯。"
            % (label, cn, cm, min_churn - 1, min_churn, min_churn))


# ── 断言 2：none 必须真的不回收 ───────────────────────────────────
def check_none_never_collects(m, label):
    cn = m["none"]["collections"]
    if cn != 0:
        raise Fail("%s: --gc=none 下 collections=%d，应为 0。\n"
                   "    arena 后端必须一次都不回收；>0 说明命令行没生效，"
                   "或 arena 实现里混进了回收。" % (label, cn))
    if m["none"]["bytes_freed"] != 0:
        raise Fail("%s: --gc=none 下 bytes_freed=%d，应为 0。\n"
                   "    arena 不得释放任何内存（方案 §2 维度 5 的 "
                   "nogc_oom_no_free_in_none）。"
                   % (label, m["none"]["bytes_freed"]))


# ── 断言 3：mark-sweep 必须真的回收 ───────────────────────────────
def check_mark_sweep_collects(m, label):
    cm = m["mark-sweep"]["collections"]
    if cm <= 0:
        raise Fail("%s: --gc=mark-sweep 下 collections=%d，应 >0。\n"
                   "    默认后端必须是 mark-sweep（GcOptions.hpp:58）；"
                   "==0 说明 GC 压根没跑起来。" % (label, cm))


# ── 断言 4：stats 走 stdout，stderr 保持干净 ──────────────────────
def check_stats_on_stdout(m, label):
    """方案 §4.2 写的是「解析 stderr」—— 那是错的，这里把实测钉住。

    一旦哪天统计块改道 stderr，`parse_mode_assertion()` 那条预留接口会
    静默拿到空串。宁可在这里红。
    """
    if STATS_MARKER not in m["none"]["_stdout"]:
        raise Fail("%s: --gc=none 的 stdout 里没有 %r。\n"
                   "    统计块的位置变了？parse_stats 会拿到 None。"
                   % (label, STATS_MARKER))
    if m["none"]["_stderr"].strip():
        raise Fail("%s: --gc=none 的 stderr 非空: %r\n"
                   "    实测 stderr 应为空串（统计块全在 stdout）。"
                   % (label, m["none"]["_stderr"][:200]))


# ── 断言 5：stdout 层归 .expected，stats 层归本文件 ────────────────
def check_stdout_vs_expected(path, label):
    """不带 --gc-stats 跑一次，与 `.expected` 比对（stdout 层）。

    这一条**不是**后端判据，只是守住「两行常量输出没被改坏」。
    分配量相关的任何东西都不在这里断言 —— 实测 `churn(30000)` → `churn(1)`
    时它仍然全绿（E6 报告 §4），所以它对分配量**零分辨率**。
    """
    exp = norm(open(EXPECTED, encoding="utf-8").read()).splitlines()
    for gc in ("none", "mark-sweep"):
        rc, out, err = run(path, gc, stats=False)
        if rc != 0:
            raise Fail("%s: --gc=%s 不带 --gc-stats 跑失败 rc=%r stderr=%r"
                       % (label, gc, rc, err[:200]))
        got = norm(out).splitlines()
        if exp != got:
            raise Fail("%s: --gc=%s 的 stdout 与 .expected 不一致\n"
                       "    expected=%r\n"
                       "    got     =%r" % (label, gc, exp, got))


def verify_corpus(path, label, min_churn=PRECONDITION_MIN_CHURN):
    m = measure(path, label)

    # 顺序不是随意的：**前提检查必须最先跑**。
    # 分配量掉到悬崖以下时，`check_mark_sweep_collects` 也会红
    # （collections=0 不 >0），但那句话说错了 —— 它会把「分配量不足」
    # 报成「默认后端不是 mark-sweep」，把人引向完全错误的方向
    # （去查 GcOptions.hpp 的默认值，而真正的原因是分配量太小）。
    # 先跑前提检查，失败理由才会是「分配量不足，探针无区分度」。
    check_precondition(m, label, min_churn)
    check_none_never_collects(m, label)
    check_mark_sweep_collects(m, label)
    check_stats_on_stdout(m, label)
    check_stdout_vs_expected(path, label)
    return m


# ── 悬崖实测：把悬崖位置本身测出来 ────────────────────────────────
def _rewrite_churn(src, new_n):
    """把**代码里**的 `churn(CORPUS_CHURN)` 改成 `churn(new_n)`，原样保留注释。

    为什么不能直接 `src.replace(anchor, ...)`：语料头部有一段讲悬崖的注释，
    本线自己写的时候在注释里也写了 `churn(30000)`，于是锚点出现两次、
    改写直接失效（E6 首次跑 `--self-test` 实测撞到，`Fail` 直接抛出）。
    注释里出现锚点不是罪 —— 但「改副本」这件事必须**确定**：只改代码里
    那唯一一处，注释一个字都不动，副本与真语料的差别就只有分配量本身。

    抛 `Fail` 而不是静默：代码里出现第二个锚点意味着有人复制了一行调用，
    改哪一处会改变语义，必须人工确认。
    """
    anchor = "churn(%d)" % CORPUS_CHURN
    out, hits = [], 0
    for ln in src.split("\n"):
        code, sep, comment = ln.partition("//")
        n = code.count(anchor)
        if n:
            hits += n
            code = code.replace(anchor, "churn(%d)" % new_n)
        out.append(code + sep + comment)
    if hits != 1:
        raise Fail("语料**代码**里 %r 出现 %d 次（注释里的不算），"
                   "无法安全改写副本，需要恰好 1 次。" % (anchor, hits))
    return "\n".join(out)


def measure_cliff(workdir, lo=1, hi=6000):
    """二分实测悬崖位置：返回 (无区分度的最大 n, 有区分度的最小 n)。

    判据里写死 2570 是**结论**；这里把它**重新测一遍**。两者不一致就红，
    这样阈值将来被合法调整时不会有人来改常数 —— 改常数的人必须同时
    面对「实测值变了」这个证据。
    """
    src = open(CASE, encoding="utf-8").read()
    # 先按原样校验一次锚点唯一性，错误信息在调用点更贴切。
    _rewrite_churn(src, CORPUS_CHURN)

    def disc(n):
        p = os.path.join(workdir, "cliff_%d.eko" % n)
        with open(p, "w", encoding="utf-8", newline="") as f:
            f.write(_rewrite_churn(src, n))
        try:
            m = measure(p, "churn(%d)" % n)
        except Fail:
            return False
        return m["none"]["collections"] != m["mark-sweep"]["collections"]

    # lo 侧无区分度、hi 侧有区分度，两端各测一次 —— 否则二分可能停在一个
    # 「整段都无区分度」或「整段都有区分度」的区间上，得出假悬崖。
    if disc(lo):
        raise Fail("churn(%d) 就已有区分度，悬崖在更低下处；"
                   "请把搜索下界调小后重测。" % lo)
    if not disc(hi):
        raise Fail("churn(%d) 仍无区分度，悬崖在更高处；"
                   "请把搜索上界调大后重测。" % hi)
    while lo + 1 < hi:
        mid = (lo + hi) // 2
        if disc(mid):
            hi = mid
        else:
            lo = mid
    return lo, hi


# ── 变异验证：证明本判据抓得住错 ─────────────────────────────────
def self_test():
    """在**临时副本**上制造三类故障，确认判据变红。

    绝不改仓库里的语料。副本建在 mkdtemp 里，finally 清理。
    """
    work = tempfile.mkdtemp(prefix="verify-mode-oracle-")
    print("self-test: 变异验证（临时副本，仓库语料零改动）")
    print("  temp workspace: %s" % work)
    src = open(CASE, encoding="utf-8").read()
    cases = []

    def write(name, text):
        p = os.path.join(work, name)
        with open(p, "w", encoding="utf-8", newline="") as f:
            f.write(text)
        return p

    # 变异 1（核心）：分配量降到悬崖以下 ⇒ 判据必须红，且理由是「无区分度」
    cases.append((
        "M1 churn(%d)->churn(1)（悬崖以下，Y7 M1 用的那个变异）" % CORPUS_CHURN,
        write("m1.eko", _rewrite_churn(src, 1)),
        "分配量不足，探针无区分度"))

    # 变异 2：分配量恰好落在悬崖下沿
    cases.append((
        "M2 churn(%d)（悬崖下沿，差一个触发点）" % (PRECONDITION_MIN_CHURN - 1),
        write("m2.eko", _rewrite_churn(src, PRECONDITION_MIN_CHURN - 1)),
        "分配量不足，探针无区分度"))

    # 变异 3：arena 被偷偷换回 GC（none 模式下也回收）
    #   --gc=none 本该一次不回收。若实现退化成两种模式都跑 GC，
    #   collections 会变 >0。这一条守的是「命令行参数真的生效」。
    cases.append((
        "M3 模拟『--gc=none 未生效』（用 mark-sweep 的统计冒充 none）",
        None,  # 特殊处理，见下
        "NONE_CORRUPTED"))

    # 变异 4：stdout 层被改坏 ⇒ .expected 比对必须红
    cases.append((
        "M4 改坏 stdout 常量（ORACLE_OK -> ORACLE_BROKEN）",
        write("m4.eko", src.replace('print("ORACLE_OK")',
                                     'print("ORACLE_BROKEN")')),
        "stdout 与 .expected 不一致"))

    # 变异 5：统计块降级（Interpreter.hpp:956 的「GC Stats: 不可用」分支）
    #   这是真实存在的失败路径：VM 没暴露 GC 时，统计块会变成一句提示而不是
    #   四个数字。**绝不能**被读成 collections=0（= arena 一次没回收），
    #   那会让整个判据在「压根没拿到统计」时静默通过。
    cases.append((
        "M5 统计块降级为『GC Stats: 不可用』（VM 未暴露 GC）",
        None,  # 特殊处理，见下
        "STATS_DEGRADED"))

    ok = True
    try:
        for label, path, expect in cases:
            if expect == "NONE_CORRUPTED":
                # 直接构造一个「none 也在回收」的观测，喂给断言函数。
                m = measure(path or CASE, "M3")
                m["none"] = dict(m["mark-sweep"])
                try:
                    check_none_never_collects(m, "M3")
                except Fail as e:
                    print("  [PASS] %s\n         -> 判据变红: %s"
                          % (label, str(e).splitlines()[0]))
                else:
                    print("  [FAIL] %s\n         -> 判据**没**变红，判据有洞"
                          % label)
                    ok = False
                continue

            if expect == "STATS_DEGRADED":
                # 喂一段「统计块降级」的 stdout 给 parse_stats：
                # 必须返回 None，**不能**返回 collections=0。
                degraded = ("oracle_last 10 1 10\nORACLE_OK\n"
                            "=== GC Stats: 不可用（VM 未暴露 GC） ===\n")
                got = parse_stats(degraded)
                if got is not None:
                    print("  [FAIL] %s\n"
                          "         -> parse_stats 返回了 %r，"
                          "降级统计块被读成了有效数字" % (label, got))
                    ok = False
                    continue
                m = {k: {"_stdout": degraded, "_stderr": "",
                         "collections": 0, "objects_alive": 0,
                         "bytes_freed": 0, "bytes_allocated": 0}
                     for k in ("none", "mark-sweep")}
                try:
                    check_stats_on_stdout(m, "M5")
                except Fail as e:
                    print("  [PASS] %s\n         -> 判据变红: %s"
                          % (label, str(e).splitlines()[0]))
                else:
                    print("  [FAIL] %s\n         -> 判据**没**变红，判据有洞"
                          % label)
                    ok = False
                continue

            try:
                verify_corpus(path, label)
            except Fail as e:
                msg = str(e)
                hit = expect in msg
                print("  [%s] %s" % ("PASS" if hit else "PASS(理由不同)", label))
                print("         -> 判据变红: %s" % msg.splitlines()[0].strip())
                if not hit:
                    print("         [注意] 期望理由含 %r，实际理由不同 —— "
                          "请确认判据仍在抓同一件事" % expect)
            else:
                print("  [FAIL] %s\n         -> 判据**没**变红，判据有洞" % label)
                ok = False

        # 悬崖实测 vs 写死的下界
        print()
        print("  悬崖实测中（二分）...")
        lo, hi = measure_cliff(work)
        print("  实测: churn(%d) 无区分度 / churn(%d) 有区分度" % (lo, hi))
        print("  判据里写死: PRECONDITION_MIN_CHURN = %d" % PRECONDITION_MIN_CHURN)
        if hi != PRECONDITION_MIN_CHURN:
            print("  [FAIL] 悬崖位置与写死值不一致（实测 %d vs 写死 %d）。"
                  "\n         这不是「顺手改个常数」—— 请先查清是 GC 阈值变了"
                  "\n         还是探针语料变了，再决定改哪边。"
                  % (hi, PRECONDITION_MIN_CHURN))
            ok = False
        else:
            print("  [PASS] 悬崖位置与写死值一致")
        if hi > PRECONDITION_MIN_CHURN * PRECONDITION_SLACK:
            print("  [FAIL] 悬崖位置 %d 超出判据容差（%d = 下界 x %d）"
                  % (hi, PRECONDITION_MIN_CHURN, PRECONDITION_SLACK))
            ok = False
    finally:
        shutil.rmtree(work, ignore_errors=True)
        print("  temp workspace 已清理")

    print()
    print("self-test: %s" % ("全部变异都被判据抓住" if ok else "**有变异没被抓到**"))
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser(
        description="nogc_mode_oracle 的后端判据（收口清单 E6）。"
                    "跑两个后端、解析 --gc-stats、断言 collections，"
                    "并守住「分配量必须大到有区分度」这个前提。")
    ap.add_argument("--self-test", action="store_true",
                    help="变异验证：确认判据抓得住错（在临时副本上做）")
    ap.add_argument("--measure-cliff", action="store_true",
                    help="二分实测悬崖位置并打印（不跑其它断言）")
    ap.add_argument("--eko", help="ekoc.exe 路径（默认 build/baseline/ekoc.exe）")
    args = ap.parse_args()

    global EKO
    if args.eko:
        EKO = os.path.abspath(args.eko)

    if not os.path.exists(EKO):
        print("ERROR: ekoc.exe not found: %s" % EKO)
        print("       可用 --eko 指定，或设 $env:EKO_BIN")
        print("       注意: interpreter\\ 旁边的 DLL 数实测为 0，"
              "直接跑会 0xC0000135（收口清单 E5）")
        return 2
    if not os.path.exists(CASE):
        print("ERROR: 用例不存在: %s" % CASE)
        return 2

    if args.measure_cliff:
        work = tempfile.mkdtemp(prefix="verify-mode-oracle-cliff-")
        try:
            lo, hi = measure_cliff(work)
            print("实测悬崖: churn(%d) 无区分度 / churn(%d) 有区分度"
                  % (lo, hi))
            print("判据写死: PRECONDITION_MIN_CHURN = %d" % PRECONDITION_MIN_CHURN)
            return 0 if hi == PRECONDITION_MIN_CHURN else 1
        finally:
            shutil.rmtree(work, ignore_errors=True)

    sha_before = sha256_file(EKO)
    if sha_before != BASELINE_SHA256:
        print("WARN: exe sha256 与已知基线不同，可能被重建过")
        print("      实测 %s" % sha_before)
        print("      基线 %s" % BASELINE_SHA256)

    if args.self_test:
        rc = self_test()
        sha_after = sha256_file(EKO)
        if sha_before != sha_after:
            print("ERROR: 测量期间 exe 被换掉了，跑前 %s / 跑后 %s"
                  % (sha_before[:16], sha_after[:16]))
            return 2
        return rc

    print("E6 模式判据  exe=%s" % EKO)
    print("  exe sha256 = %s" % sha_before)
    print("  语料 sha256 = %s  %s" % (sha256_file(CASE), os.path.basename(CASE)))
    print()
    try:
        m = verify_corpus(CASE, "语料")
    except Fail as e:
        print("FAIL: %s" % e)
        return 1

    print("  --gc=none        collections=%-6d objects_alive=%-6d bytes_freed=%d"
          % (m["none"]["collections"], m["none"]["objects_alive"],
             m["none"]["bytes_freed"]))
    print("  --gc=mark-sweep  collections=%-6d objects_alive=%-6d bytes_freed=%d"
          % (m["mark-sweep"]["collections"], m["mark-sweep"]["objects_alive"],
             m["mark-sweep"]["bytes_freed"]))
    print()
    print("PASS: 两个后端可区分（none=%d / mark-sweep=%d），"
          "stdout 与 .expected 一致"
          % (m["none"]["collections"], m["mark-sweep"]["collections"]))
    print("      注意: 后端判据由本文件独占；nogc_mode_oracle.expected "
          "只守 stdout 两行常量")
    print("      （实测它对分配量零分辨率: churn(30000)->churn(1) 仍全绿）")

    sha_after = sha256_file(EKO)
    if sha_before != sha_after:
        print()
        print("ERROR: 测量期间 exe 被换掉了，跑前 %s / 跑后 %s —— 本轮结论作废"
              % (sha_before[:16], sha_after[:16]))
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
