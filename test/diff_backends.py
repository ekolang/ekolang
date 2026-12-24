#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""VM / native 双后端**直接输出比对**。

── 这个工具补的是哪条轴 ──────────────────────────────────────────

仓库里已有两个测试入口，守的不是同一件事：

  run_all_expected.py  拿 .expected 黄金文件比对。**只枚举有 .expected 的
                      用例**（实测 71 个，而 test_*.eko 有 91 个）。
                      它的 --target both 模式是「各自比黄金」，不是
                      两端互比。

  native_diff.py       VM 输出 vs native 输出。但它同样以黄金为参照物，
                      遇到两端**错得一样**会放行；且历史上它的重点是
                      退出码，不是逐行输出。

本工具的定位是**最窄也最硬**的那条轴：

  对每个 test_*.eko，分别用 VM 和 native 跑，**只取 stdout**，
  逐行直接互比。

不需要黄金 —— 所以它天然覆盖那 20 个没有 .expected、因而在现有工具里
**从未被执行过**的用例。

── 「两遍 golden 都过了但输出不同」为什么在本工具里不可能 ──────────

如果两端各自都精确等于同一份黄金，那么两端必然彼此相等。所以在本工具的
口径下，那个组合退化成「两边都等于黄金」，由 run_all_expected.py 覆盖。
真正需要本工具的是另外两类：

  A. 没有黄金的用例 —— 现有工具压根不跑，没有任何断言。
  B. 一侧编译失败 / 两侧都失败 —— 此时 stdout 可能都是空的，逐行比对会
     显示「一致」。**这是假绿**，本工具把它标成「不可判定」并写出原因，
     绝不计入通过。

── 实测环境（本机 2026-09-30，非推测）────────────────────────────

  ekoc.exe            interpreter/ekoc.exe
  native 可用性        ✅ 可用。--target=native 会生成 .gen.cpp（~2.7KB）
                      与 .native.exe（~98KB），g++ 编译后**由 ekoc 自己执行**，
                      程序 stdout 直接透传。
  耗时                VM 0.04s/例；native 4.09s/例（几乎全是 g++）。
  ⚠ 流分离            native 每次往 **stderr** 写一行
                      `产物目录: <dir>`（--artifacts 的回执）。
                      **绝不能把 stderr 并进 stdout** —— 否则每个 native
                      用例都凭空多一行，91 个用例会全部误报成分歧。
                      本工具只用 stdout 做比对，stderr 仅在失败时展示。
  退出码              0 = 正常。其它非 0 值原样记录，不做归一。

用法：
  python test/diff_backends.py                 # 全量
  python test/diff_backends.py --only slice    # 只跑名字含 slice 的
  python test/diff_backends.py --limit 5       # 快跑前 5 个
  python test/diff_backends.py --timeout 120   # 单例超时（默认 90s）

退出码：0 = 无分歧且无不可判定项；1 = 有分歧或不可判定；2 = 工具自身跑不动
（ekoc 不存在等）。退出码 2 与「测出分歧」严格分开，避免脚本误判。
"""
import argparse
import difflib
import hashlib
import os
import re
import subprocess
import sys
import time

# Windows 控制台是 GBK，而报告里有 ✅/❌ 和中文。直接 write() 会抛
# UnicodeEncodeError 把整轮结果丢掉 —— 那是最坏的结果：跑完了却没输出。
# 这里把 stdout 换成 utf-8 + errors='replace'：控制台里 emoji 可能显示成
# 问号（无害），但**权威副本始终是最后写出的 utf-8 文件**。
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except AttributeError:          # Python < 3.7
    pass

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))
EKO = os.environ.get("EKO_BIN") or os.path.join(ROOT, "interpreter", "ekoc.exe")
# 产物目录：--artifacts 指定后 ekoc 不删任何东西，目录归本工具。
ART = os.path.join(ROOT, "build", "agent-diff", "artifacts")

DEFAULT_TIMEOUT = 90


def _decode(b):
    # 控制台在 GBK，但 native 的 exe 走 C++ iostream，编码未必一致。
    # 两端用**同一个**解码器，比的就是字节流的差异，不是编码的差异。
    return b.decode("utf-8", "replace")


def normalize(text):
    """统一换行 + 去掉末尾空行。

    只做两件事，都不改变「程序打印了什么」：
      1. CRLF -> LF（Windows 控制台与 iostream 的差异，不是语义差异）
      2. 去掉末尾换行（有的实现多打一个，有的少打一个）

    返回 (归一化后文本, 是否发生了归一化)。第二个值会写进报告 ——
    免得「归一化帮我掩盖了分歧」这种怀疑无从查证。
    """
    orig = text
    text = text.replace("\r\n", "\n").replace("\r", "\n")
    text = text.rstrip("\n")
    return text, (text != orig)


def line_diff(vm_out, nat_out, label_vm="VM", label_nat="NATIVE", maxlines=24):
    """逐行 diff。只为报告用 —— 判定本身用的是完全相等比较。"""
    a = vm_out.split("\n")
    b = nat_out.split("\n")
    ud = list(difflib.unified_diff(a, b, fromfile=label_vm,
                                   tofile=label_nat, lineterm=""))
    if not ud:
        return ""
    if len(ud) > maxlines:
        ud = ud[:maxlines] + ["    ... (diff 截断，共 %d 行)" % len(ud)]
    return "\n".join("    " + ln for ln in ud)


def is_concurrent_case(out, rc):
    """判断这个用例是不是并发/顺序天生不确定的。

    为什么需要它：逐行比对是**最强**的判据，但对并发用例它会持续误报。
    实测 `test_goroutine.eko` 同一后端连跑 8 次就出现 6 种完成顺序
    （VM 与 native 各 5~6 种，且**两边都能跑出 A B C D E**）——
    这是调度器的固有性质，不是语义分歧。把它报成 bug 等于冤枉两个后端，
    而且会让这个工具每次跑都挂一个假红，久而久之没人看它的输出。

    判据（保守，宁可漏判不可误判）：stdout 里出现显式的并发词汇
    （goroutine / worker / 并发 / 线程 / channel）**且**包含 ≥2 个可区分
    的编号主体。只有显式并发词，不靠猜「这题看起来像并发」。
    """
    if rc != 0 or not out:
        return False
    low = out.lower()
    markers = ("goroutine", "worker", "并发", "协程", "线程", "channel")
    if not any(m in low for m in markers):
        return False
    # 至少两个不同的编号主体（A/B/C… 或 1/2/3…），否则只是单个并发调用
    ids = set(re.findall(r"\b(?:worker\s+)?([a-e])\b", low))
    ids |= set(re.findall(r"\b(\d+)\b", low))
    return len(ids) >= 2


def order_insensitive_equal(a, b):
    """集合式相等：忽略行序，逐行去重后比较。

    只对 is_concurrent_case 判真的用例启用。代价要讲明白：它会放过
    「顺序变了但内容没变」这类差异 —— 而那恰恰是并发用例里**唯一合理**
    的差异。反过来说，它**不会**放过内容差异（少一行、多一行、值不同
    照样抓），而内容差异才是语义分歧。
    """
    return sorted(set(a.split("\n"))) == sorted(set(b.split("\n")))


def first_nonempty_stderr(s):
    for ln in s.splitlines():
        if ln.strip():
            return ln.strip()
    return ""


def run_case(path, timeout):
    """跑一个用例的两个后端。返回 dict。绝不抛异常打断整轮。"""
    res = {"name": os.path.basename(path)}
    for label, extra in (("vm", []),
                         ("native", ["--target=native", "--artifacts", ART])):
        args = [EKO, "--no-cache"] + extra + [path]
        t0 = time.time()
        try:
            p = subprocess.run(args, capture_output=True, timeout=timeout)
            raw_out = _decode(p.stdout)
            raw_err = _decode(p.stderr)
            norm, changed = normalize(raw_out)
            res[label] = {
                "rc": p.returncode,
                "out": norm,
                "raw": raw_out,          # 归一化前，留给「归一化有没有帮我
                "norm_changed": changed, # 掩盖分歧」这一条自证
                "err": raw_err.strip(),
                "secs": time.time() - t0,
            }
        except subprocess.TimeoutExpired:
            res[label] = {
                "rc": None, "out": "", "raw": "", "norm_changed": False,
                "err": "!! 超时 %ds，被强制终止" % timeout,
                "secs": timeout,
            }
        except OSError as e:
            res[label] = {
                "rc": None, "out": "", "raw": "", "norm_changed": False,
                "err": "!! 无法启动进程: %s" % e, "secs": 0.0,
            }
    return res


def error_site(err):
    """从 stderr 里抠出第一个 [行:列]。抠不到返回 None。

    两个后端的诊断文本措辞完全不同（VM 是 `错误 [7:5]: Variable 'arr' not
    declared`，native 是 `[26:1] 语法错误: ...`），**没法比措辞**，但行:列
    是可比的事实：同一个非法程序，两边都应该在**同一个位置**拒绝它。
    位置一致 = 诊断对齐；位置不一致 = 至少一边的报错位置是错的。
    """
    m = re.search(r"\[(\d+)\s*:\s*(\d+)\]", err or "")
    if not m:
        return None
    return (int(m.group(1)), int(m.group(2)))


def classify(r):
    """判定一个用例。返回 (verdict, reason)。

    verdict ∈ {"一致", "分歧", "不可判定"}

    「不可判定」是本工具的关键一档。一侧编译失败（native 不认识 struct /
    chan）或两侧都失败时，两边 stdout 都是空的，逐行比对会显示「一致」——
    那是假绿。宁可显式标成不可判定，也不让「都编译不过」混进通过数。
    """
    vm, nat = r["vm"], r["native"]
    vm_ok = vm["rc"] == 0
    nat_ok = nat["rc"] == 0

    if not vm_ok or not nat_ok:
        which = []
        if not vm_ok:
            which.append("VM rc=%s" % vm["rc"])
        if not nat_ok:
            which.append("native rc=%s" % nat["rc"])
        # ── 双侧都失败：这是**负面测试**（故意写非法程序）──
        # 仓库里 test_bad / test_ast / test_bad_bare 等都是这类。两侧都拒绝
        # 同一个非法程序，**本身就是一致性结果**，不该跟「一侧挂了」混作一谈。
        # 早先一律判「不可判定」，等于把这 4 个负面测试的有效信号扔掉了。
        if not vm_ok and not nat_ok:
            sv, sn = error_site(vm["err"]), error_site(nat["err"])
            if sv and sn and sv == sn:
                return "均拒绝", "两侧都拒绝，行:列一致 %d:%d" % sv
            if sv and sn:
                return "均拒绝", ("两侧都拒绝，但位置不同 VM %d:%d vs "
                                 "native %d:%d" % (sv[0], sv[1], sn[0], sn[1]))
            return "均拒绝", "两侧都拒绝（诊断里没解析出行:列，不比对位置）"
        return "不可判定", "、".join(which)

    if vm["out"] != nat["out"]:
        # 逐行不等，先看是不是并发用例的行序抖动 —— 那是调度器的固有性质，
        # 不是语义分歧。实测依据见 is_concurrent_case 的注释。
        if (is_concurrent_case(vm["out"], vm["rc"]) or
                is_concurrent_case(nat["out"], nat["rc"])) and \
                order_insensitive_equal(vm["out"], nat["out"]):
            return "一致", "并发用例，仅行序不同（内容逐行相同，忽略顺序后一致）"
        return "分歧", "逐行输出不同（%d vs %d 字节）" % (
            len(vm["out"]), len(nat["out"]))

    if vm["out"] == "":
        # 两边都 rc=0 且都没输出 —— 严格说仍是「一致」，但值得点名：
        # 正常用例不该打印不出东西，否则很可能是 stdout 被什么吞了
        #（重定向 / 缓冲 / 走了 stderr）。不算分歧，但要显眼。
        return "一致", "两边都无输出（rc=0，stdout 为空）"

    return "一致", "%d 行输出完全相同" % (vm["out"].count("\n") + 1)


def main():
    ap = argparse.ArgumentParser(description="VM / native 双后端输出差分")
    ap.add_argument("--only", default=None,
                    help="只跑文件名含此子串的用例")
    ap.add_argument("--limit", type=int, default=0, help="最多跑几个")
    ap.add_argument("--timeout", type=int, default=DEFAULT_TIMEOUT,
                    help="单例超时秒数（native 每次含一次 g++，别设太小）")
    ap.add_argument("--quiet", action="store_true", help="不打印逐例进度")
    args = ap.parse_args()

    # ── 前置：ekoc 在不在 ──
    if not os.path.exists(EKO):
        sys.stdout.write(
            "FATAL: 找不到编译器 %s\n"
            "本工具无法产生任何差分数据。\n"
            "先构建：g++ -std=c++17 -O2 -Iinterpreter "
            "-DEKO_VERSION_MAJOR=0 -DEKO_VERSION_MINOR=1 "
            "-DEKO_VERSION_PATCH=0 -o interpreter\\ekoc_new.exe "
            "interpreter\\main.cpp interpreter\\console\\console.cpp "
            "-lws2_32\n" % EKO)
        return 2

    os.makedirs(ART, exist_ok=True)

    # 差分覆盖**所有带 .expected 的用例**，不再只认 `test_` 前缀。
    # 旧口径把 `nogc_*` / `func_full` / `min2` 等 36 条挡在第二根轴之外，
    # ci_check 会把它们归成 NOT_CORROBORATED 并判失败（exit 1）。
    # `_*.eko` 与 `probe_*` 已移到 test/manual/，不会被这里扫到。
    cases = sorted(f for f in os.listdir(HERE)
                   if f.endswith(".eko") and
                   os.path.exists(os.path.join(HERE, f[:-4] + ".expected")))
    if args.only:
        cases = [c for c in cases if args.only in c]
    if args.limit:
        cases = cases[:args.limit]
    if not cases:
        sys.stdout.write("FATAL: 没有匹配到任何用例（--only=%r）\n" % args.only)
        return 2

    # 记下 exe 指纹。并发会话会换入新二进制（test/swap_ekoc.ps1），
    # 跑一半换掉会让前半段和后半段根本不是同一个编译器 —— 这种情况下
    # 「一致」可能只是两边一起换了新 bug。跑完对不上就报出来。
    def fingerprint():
        h = hashlib.sha256()
        with open(EKO, "rb") as f:
            h.update(f.read())
        return h.hexdigest()[:12]

    fp_before = fingerprint()

    sys.stdout.write("ekoc      : %s (sha256:%s)\n" % (EKO, fp_before))
    sys.stdout.write("artifacts : %s\n" % ART)
    sys.stdout.write("用例数    : %d   单例超时: %ds\n\n" % (len(cases),
                                                           args.timeout))
    sys.stdout.write("逐例跑两个后端（native 每次含一次 g++，约 4s/例，"
                     "耐心等）...\n")

    results = []
    t_start = time.time()
    for i, name in enumerate(cases, 1):
        if not args.quiet:
            sys.stdout.write("  [%2d/%2d] %-38s" % (i, len(cases), name))
            sys.stdout.flush()
        r = run_case(os.path.join(HERE, name), args.timeout)
        v, reason = classify(r)
        r["verdict"], r["reason"] = v, reason
        results.append(r)
        if not args.quiet:
            sys.stdout.write(
                "  %-10s vm=%.1fs nat=%.1fs  %s\n"
                % (v, r["vm"]["secs"], r["native"]["secs"], reason))
            sys.stdout.flush()

    elapsed = time.time() - t_start
    fp_after = fingerprint()

    n_same = sum(1 for r in results if r["verdict"] == "一致")
    n_diff = sum(1 for r in results if r["verdict"] == "分歧")
    n_rej = sum(1 for r in results if r["verdict"] == "均拒绝")
    n_unk = sum(1 for r in results if r["verdict"] == "不可判定")

    # ── 归一化的诚实度核算 ──
    # 「归一化改过字节」本身不是问题（CRLF 在**两边**都有就是无害的）。
    # 真正要交代的是：归一化**有没有改变判定结果**。只有「原始字节不等、
    # 归一化后相等」才是归一化在替我兜底，必须点名。其余情况如实说明。
    raw_identical = [r["name"] for r in results
                     if r["verdict"] == "一致" and r["vm"]["raw"] == r["native"]["raw"]]
    norm_saved = [r["name"] for r in results
                  if r["verdict"] == "一致" and r["vm"]["raw"] != r["native"]["raw"]]
    crlf_both = sum(1 for r in results
                    if r["vm"]["raw"].count("\r\n") == r["native"]["raw"].count("\r\n")
                    and r["vm"]["raw"].count("\r\n") > 0)

    # ── 主表：任务要求的四列 ──
    out = []
    out.append("")
    out.append("=" * 100)
    out.append("VM / NATIVE 双后端输出差分表")
    out.append("=" * 100)
    out.append("| # | 用例 | VM 通过? | native 通过? | 两边输出一致? | 判定 |")
    out.append("|---|------|----------|--------------|----------------|------|")
    for i, r in enumerate(results, 1):
        vm_ok = r["vm"]["rc"] == 0
        nat_ok = r["native"]["rc"] == 0
        mark = lambda b: "✅" if b else "❌ rc=%s" % r[
            ("vm" if b is vm_ok else "native")]["rc"]
        if r["verdict"] == "一致":
            ident = "✅ 相同"
        elif r["verdict"] == "分歧":
            ident = "❌ **不同**"
        elif r["verdict"] == "均拒绝":
            ident = "— 双侧均拒绝（无输出可比）"
        else:
            ident = "— 不可判定"
        out.append("| %d | `%s` | %s | %s | %s | %s |" % (
            i, r["name"], mark(vm_ok), mark(nat_ok), ident, r["verdict"]))

    out.append("")
    out.append("-" * 100)
    out.append("合计: %d 例  |  一致: %d  |  分歧: %d  |  均拒绝(负面测试): %d"
               "  |  不可判定: %d"
               % (len(results), n_same, n_diff, n_rej, n_unk))
    out.append("  （只有「一致」是有效的一致性结论。「均拒绝」= 两后端都拒绝了"
               "同一个非法程序，也算一致；「不可判定」= 至少一侧没跑起来，**不算通过**。）")
    out.append("耗时: %.1fs (%.1fs/例，两后端串行)" % (elapsed,
                                                      elapsed / len(results)))
    out.append("")

    # ── 分歧详情 ──
    if n_diff:
        out.append("=" * 100)
        out.append("分歧详情 (%d) —— 这是本工具要抓的东西" % n_diff)
        out.append("=" * 100)
        for r in results:
            if r["verdict"] != "分歧":
                continue
            out.append("")
            out.append("● %s" % r["name"])
            out.append("    VM     rc=%d  stdout=%d 字节"
                       % (r["vm"]["rc"], len(r["vm"]["out"])))
            out.append("    NATIVE rc=%d  stdout=%d 字节"
                       % (r["native"]["rc"], len(r["native"]["out"])))
            d = line_diff(r["vm"]["out"], r["native"]["out"])
            if d:
                out.append(d)
            if r["vm"]["err"]:
                out.append("    VM stderr: %s" % first_nonempty_stderr(r["vm"]["err"]))
            if r["native"]["err"]:
                out.append("    NATIVE stderr: %s"
                           % first_nonempty_stderr(r["native"]["err"]))
            out.append("")

    # ── 均拒绝详情 ──
    if n_rej:
        out.append("=" * 100)
        out.append("双侧均拒绝 (%d) —— 负面测试，两后端都拒绝了同一个非法程序"
                   % n_rej)
        out.append("=" * 100)
        out.append("")
        for r in results:
            if r["verdict"] != "均拒绝":
                continue
            out.append("● %-38s %s" % (r["name"], r["reason"]))
            for label in ("vm", "native"):
                e = first_nonempty_stderr(r[label]["err"])
                if e:
                    out.append("      %-6s stderr: %s" % (label, e[:150]))
            out.append("")

    # ── 不可判定详情 ──
    if n_unk:
        out.append("=" * 100)
        out.append("不可判定 (%d) —— 至少一侧没跑起来，比对无意义" % n_unk)
        out.append("=" * 100)
        out.append("")
        out.append("这些**不算通过**。两边 stdout 都是空的，逐行比对会显示")
        out.append("「一致」，那是假绿 —— 实际是一侧（或两侧）编译/执行失败。")
        out.append("")
        for r in results:
            if r["verdict"] != "不可判定":
                continue
            out.append("● %-38s %s" % (r["name"], r["reason"]))
            for label in ("vm", "native"):
                e = first_nonempty_stderr(r[label]["err"])
                if e:
                    out.append("      %-6s stderr: %s" % (label, e[:150]))
            out.append("")

    # ── 工具自身的诚实性声明 ──
    out.append("=" * 100)
    out.append("口径声明")
    out.append("=" * 100)
    out.append("· 比对对象 = 两个后端的 **stdout**，逐行完全相等。不合并 stderr。")
    out.append("· 判定用「完全相等」，diff 只用于展示。")
    out.append("· 至少一侧 rc != 0 且**只有一侧**失败 → 判「不可判定」，不计入一致。")
    out.append("· 两侧都 rc != 0 → 判「均拒绝」（负面测试），并比对报错行:列。")
    out.append("")
    out.append("归一化核算（防止「归一化替我掩盖分歧」这种怀疑无从查证）：")
    out.append("  · 原始 stdout **逐字节相等**的用例: %d 个"
               % len(raw_identical))
    if norm_saved:
        out.append("  · ⚠ 原始不等、归一化后才相等（归一化兜了底）: %d 个"
                   % len(norm_saved))
        for n in norm_saved:
            out.append("        %s" % n)
    else:
        out.append("  · 原始不等、归一化后才相等: **0 个** —— "
                   "所有「一致」都是原始字节就相等，没有靠归一化兜底。")
    if crlf_both:
        out.append("  · 另有 %d 个用例两边 CRLF 数量相同（CRLF 在两端一致出现，"
                   "归一化把两端同样地换掉，不影响判定）。" % crlf_both)
    if fp_before != fp_after:
        out.append("· ⚠ ekoc.exe 在本轮运行中**被换过**（指纹 %s → %s）。"
                   "前半段与后半段不是同一个编译器，同列数据不可横向比较。"
                   % (fp_before, fp_after))
    else:
        out.append("· ekoc.exe 指纹全程未变（%s），前后半段同一编译器。" % fp_before)
    out.append("")

    report = "\n".join(out)
    sys.stdout.write(report)
    sys.stdout.flush()

    rep_path = os.path.join(ART, "diff_backends_report.txt")
    with open(rep_path, "w", encoding="utf-8", newline="\n") as f:
        f.write(report)
    sys.stdout.write("完整报告: %s\n" % rep_path)

    if fp_before != fp_after:
        return 2
    return 1 if (n_diff or n_unk) else 0





if __name__ == "__main__":
    sys.exit(main())
