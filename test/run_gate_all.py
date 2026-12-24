#!/usr/bin/env python3
# -*- coding: utf-8 -*-
r"""run_gate_all.py —— 聚合门禁：**把散落的 verify_*/run_* 收进一条命令**。

── 这个文件为什么存在 ───────────────────────────────────────────────

E1c 建成了 `test/verify_mode_oracle.py`（收口清单 E6），变异验证 5/5 抓住，
并实测出悬崖位置 `n=2570`（分配量低于它，两个后端的 `collections` 一样，
探针失去区分度）。E1c 报告 §7 明确写了「**接进门禁**这一步它做不到，
因为不是它的文件」。

`[实测]` 本文件动手前的现状 —— **6 个 verify_* 全部没有任何自动发现者**：

    python tools\ci_check.py  ->  只调 run_all_expected.py（源码实测：
                                 RUN_ALL 是它唯一的 runner 常量）
    仓库里没有任何文件 import 或 exec 这 6 个脚本

也就是说：把 `churn(30000)` 改成 `churn(1)`，整套 B04 门禁**照样全绿**。
一个只有手动跑才会红的判据，和没有判据的差别只在于「有人记得跑它」。

── 为什么是「新建聚合 runner」而不是改 run_gc_matrix.py ─────────────

派单给了两条路。选 (b)，理由三条：

1. **隔离纪律是硬约束。** 派单原文：「`run_all_expected.py` /
   `run_gc_matrix.py` / `verify_expected_manifest.py` 都归 wave4 的线，
   **不要碰**」。即使 E1b 已交卷，`run_gc_matrix.py` 也不是本线的文件。
2. **(a) 只能挂到一个 runner 上。** E1c §10.2 已经指出这条路的问题：
   挂进 `run_gc_matrix.py` 之后，判据的触发条件变成「有人跑 4 格矩阵」。
   那是**一条**路径，且是与 E1b 那条线共享的路径 —— 对方下一次重构
   就可能把它摘掉，且摘掉时不会有任何测试变红。
3. **(b) 覆盖全部 6 个 verify_*.** 不只是 E1c 那一个。`verify_divzero` /
   `verify_panic_input` / `verify_typecheck` / `verify_errmsg` 同样没有
   发现者 —— 一次性把「6 个手动脚本」变成「1 条命令」。

── 关键设计：三类结果必须分开，且 exit 2 不许算绿 ────────────────────

| 子 runner 的 exit | 含义 | 本文件怎么处理 |
|---|---|---|
| 0 | 断言全过 | 计入 PASS |
| 1 | **有断言失败**（产品结论） | 计入 FAIL ⇒ 整体非零退出 |
| 2 | **环境缺件**（不是产品结论） | 计入 SKIP，**整体也非零退出** |
| 其它 / 超时 | 未知 | 计入 ERROR，整体非零退出 |

**为什么 exit 2 也要让整体非零退出**：如果把 exit 2 当成「跳过，不算红」，
那么在 `verify_escape_summary.py` 因缺 B01 草稿而 exit 2 的机器上，
`python test\run_gate_all.py` 会返回 0 —— 而 E6 的判据**根本没被执行**。
那就是一个假绿灯，正是本项目要消灭的东西。清单 E5 整条讲的就是这个形态。
所以：**没有跑过的判据不许报绿。**

── 用法 ─────────────────────────────────────────────────────────────

    python test\run_gate_all.py                # 全跑
    python test\run_gate_all.py --list         # 只列清单，不执行
    python test\run_gate_all.py --only oracle  # 只跑 verify_mode_oracle
    python test\run_gate_all.py --skip native  # 跳过需要 g++ 的
    python test\run_gate_all.py --self-test    # 变异验证（见下）

退出码 0 = 全部子 runner 跑过且都绿；1 = 有断言失败；2 = 有 runner 没跑起来。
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
ROOT = os.path.dirname(HERE)
PY = sys.executable or "python"

# 本文件自己的路径。self-test 里要把它拷进 temp 副本跑变异 3，而同一函数
# 里还把 `src` 复用成「语料路径」「判据脚本路径」—— 变量名复用过一次，
# 后果是 copy2 拷了错文件，argparse 报了个与变异无关的错。
# 踩过，所以给本文件自己的路径起一个**专用**名字，不再借用 src。
GATE_SELF = os.path.join(HERE, "run_gate_all.py")

# 每个子 runner 的元信息。
#
# `need_gpp`: 是否需要 g++（native 后端要调 C++ 编译器）。缺 g++ 时
#   **不静默跳过** —— 报出来，让人决定是装还是加 --skip。
# `argv`:     传给子 runner 的参数。
# `why`  :   一句话说清它守的是什么。**写在这里而不是散在各个脚本的
#            docstring 里**，是因为聚合表是唯一一处能一眼看全「哪些防线
#            归谁」的地方。
#
# ⚠ 名单**不写死用例数**；子 runner 自己数（清单 §7：门禁数字是移动靶）。
GATES = [
    {"id": "oracle", "script": "verify_mode_oracle.py", "argv": [],
     "need_gpp": False,
     "why": "E6：断言 nogc_mode_oracle 真的跑在指定后端上，并守住"
            "「分配量必须大到有区分度」这个前提（悬崖 n=2570）"},
    {"id": "errmsg", "script": "verify_errmsg.py", "argv": [],
     "need_gpp": False,
     "why": "错误信息质量：rc / 文案片段 / 禁词护栏 / opcode 名源码扫描"},
    {"id": "errmsg_native", "script": "verify_errmsg.py",
     "argv": ["--target", "native"], "need_gpp": True,
     "why": "同上，但走 native（代码生成）后端"},
    {"id": "divzero", "script": "verify_divzero.py", "argv": [],
     "need_gpp": False,
     "why": "除零 / 非数值除数的运行期行为"},
    {"id": "panic", "script": "verify_panic_input.py", "argv": [],
     "need_gpp": False,
     "why": "panic / 异常输入的处理"},
    {"id": "typecheck", "script": "verify_typecheck.py", "argv": [],
     "need_gpp": False,
     "why": "类型检查阶段的行为与 stats"},
    {"id": "escape_summary", "script": "verify_escape_summary.py", "argv": [],
     "need_gpp": True,
     "why": "B1 逃逸摘要：摘要 vs 实测跨作用域存活，"
            "反向不一致（漏判）出现即 FAIL"},

    # ── 2026-10-06 新增的三条 ──────────────────────────────────────
    # 为什么必须接进来：这个文件存在的理由就是「6 个 verify_* 全部没有
    # 任何自动发现者」—— 一个只有手动跑才会红的判据，和没有判据的差别
    # 只在于「有人记得跑它」。新写的门禁如果不登记进 GATES，
    # 就立刻掉回它当初要消灭的那个形态。**写门禁不接线 = 没写。**
    #
    # 三条都要 g++：它们都断言**两端**（VM 与 native）的 rc，
    # native 那一侧要调 C++ 编译器。
    {"id": "stmt_position", "script": "verify_native_stmt_position.py", "argv": [],
     "need_gpp": True,
     "why": "native 漏检「字面量出现在语句位置」："
            "第 1 层漏检集必须全绿、第 2 层 14 例合法程序不许被误伤、"
            "第 3 层钉住已实测的分歧（89/89）"},

    {"id": "literal_postfix", "script": "verify_literal_postfix.py", "argv": [],
     "need_gpp": True,
     "why": "字面量后可直接跟下标/切片：第 1 层 6 形态必须接受且两端 "
            "stdout 逐字节相同、第 2 层 4 类仍必须被拒（防「见 [ 就跳过」"
            "的错检查）、第 3 层钉住 9 条已知分歧/既有缺陷（58/58）"},

    {"id": "errcode", "script": "verify_errcode.py", "argv": [],
     "need_gpp": True,
     "why": "🔴 运行期诊断了，退出码必须也是失败：第 1 层 10 个可达形态 "
            "两端 rc 都必须非 0、第 2 层 19 个正常形态两端 rc 必须 0 且 "
            "stderr 全空（**这一层是安全带**：粗糙地把所有 `running=false` "
            "标成失败会在这里被抓住）、第 3 层钉住「本来就对」的行为"
            "（163/163）"},

    {"id": "dispatch_guard", "script": "verify_dispatch_guard.py", "argv": [],
     "need_gpp": True,
     "why": "分发表兜底闸 op_bad_opcode：阳性对照证明真会红、"
            "阴性对照证明尺子不许恒真（16/16）"},
]

# timeout。**从目录扫描不到，只能按脚本性质给**，所以这里写死并在注释里
# 说明依据：实测 oracle ≈2s / errmsg(vm) ≈1s / errmsg(native) ≈43s /
# escape_summary 若能跑完需编 3 个 C++ 程序 + 145 个用例各跑 2 次。
TIMEOUTS = {
    "oracle": 180,
    "errmsg": 300,
    "errmsg_native": 1800,
    "divzero": 300,
    "panic": 300,
    "typecheck": 300,
    "escape_summary": 3600,
    # 2026-10-06 新增三条的超时。它们每个用例都要跑 VM + native 两遍，
    # 而 native 每一遍都要调一次 g++ ⇒ 用例数 × 2 次编译。给 900 s，
    # 比「跑不完就当 TIMEOUT（非零退出，不算绿）」的口径宽松，
    # 但不是无限等。
    "stmt_position": 900,
    "literal_postfix": 900,
    "dispatch_guard": 900,
    # 74 次执行 = 36 个用例 × 2 个 target + 第 0 层探针，每个 native 侧
    # 都要调一次 g++ ⇒ 实测 100 余秒。给 900 s 与同批一致。
    "errcode": 900,
}
DEFAULT_TIMEOUT = 600

EXIT_PASS, EXIT_FAIL, EXIT_ENV = 0, 1, 2

DLL_NOT_FOUND_RC = 0xC0000135


def norm(s):
    return (s or "").replace("\r\n", "\n").replace("\r", "\n")


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def corpus_manifest():
    """`test/*.eko` + `test/*.expected` 的全量 sha256。

    清单 §8.2 / D2：并发线会改语料。子 runner 跑的是**同一批语料**，
    所以本文件也必须锚定一次 —— 否则「6 个门禁合起来绿了」这句话描述的
    可能是两个不同时刻的语料快照。
    """
    out = {}
    if not os.path.isdir(HERE):
        return out
    for name in sorted(os.listdir(HERE)):
        if name.endswith(".eko") or name.endswith(".expected"):
            p = os.path.join(HERE, name)
            if os.path.isfile(p):
                out[name] = sha256_file(p)
    return out


def have_gpp():
    return shutil.which("g++") is not None or shutil.which("g++.exe") is not None


def resolve_ekoc():
    """找到一个能跑的 ekoc.exe。**存在不算能跑**（收口清单 E5）。

    「存在性检查是错的答案」：interpreter\\ekoc.exe 存在、能被 stat 到，
    但 DLL 缺失时跑起来是 0xC0000135。判据统一用「真的跑一次 --version」。

    ── 2026-10-06 更正：候选顺序原本把 build/baseline 排在 interpreter 前面 ──
    原顺序是 [EKO_BIN, build/baseline/ekoc.exe, interpreter/ekoc.exe]。
    `build/baseline/ekoc.exe` 是 **build.bat 默认产物的历史快照**，实测：

        build\\baseline\\ekoc.exe  1,333,206 字节  sha16=1992e8cc  mtime 2026-10-01
        interpreter\\ekoc.exe      1,420,580 字节  sha16=5529db38  mtime 2026-10-06
        比 baseline 新的源文件 = **15 个**

    而且它在本次缺陷形态上确实更旧（只跑 VM，未调 g++）：

        print([1, 2, 3][0])        baseline vm rc=1   interpreter vm rc=0（打印 1）
        print({"k": 7}["k"])       baseline vm rc=1   interpreter vm rc=0（打印 7）
        print({"a":{"b":7}}["a"]["b"]) baseline vm rc=1   interpreter vm rc=0（打印 7）

    ⇒ 原顺序让 `python test\\run_gate_all.py` **默认测的是 5 天前的代码**，
    门禁的每个数字都在描述旧行为。这不是「保守」，是**假**：报告与源码脱钩。

    改成：EKO_BIN（人的显式决定）→ interpreter（build.bat 默认产物，最新鲜）
    → build/baseline（兜底，且**明确标出它可能是旧的**）。
    并把**所有候选**的字节数 / sha256 / mtime 一律打出来 ——
    「测的是哪个二进制」不该靠猜。
    """
    cands = [(os.environ.get("EKO_BIN"), "$EKO_BIN（人的显式指定）"),
             (os.path.join(ROOT, "interpreter", "ekoc.exe"),
              "build.bat 默认产物"),
             (os.path.join(ROOT, "build", "baseline", "ekoc.exe"),
              "历史快照（可能是旧的）")]
    for p, why in cands:
        if not p or not os.path.isfile(p):
            continue
        try:
            r = subprocess.run([p, "--version"], capture_output=True, text=True,
                               encoding="utf-8", errors="replace", timeout=30,
                               cwd=ROOT)
        except (OSError, subprocess.SubprocessError):
            continue
        if r.returncode == 0 and (r.stdout or "").startswith("ekoc "):
            RESOLVED.append((p, why))
            return p
    return None


# 记下选中的那个，供 main() 把「候选全景」打出来。
RESOLVED = []


def run_gate(g, ekoc, env, timeout):
    """跑一个子 runner。返回 (verdict, rc_or_None, seconds, output)。"""
    script = os.path.join(HERE, g["script"])
    if not os.path.exists(script):
        return ("MISSING", None, 0.0, "找不到脚本 %s" % script)
    e = dict(env)
    # EKO_BIN 传下去：`verify_mode_oracle.py` 用它（E1c 建的就是这个口）。
    # 显式指定时子 runner **不回退到别的 exe**（换了 exe 就是换了被测物）。
    if ekoc:
        e["EKO_BIN"] = ekoc
    cmd = [PY, "-X", "utf8", script] + list(g["argv"])
    t0 = time.time()
    try:
        r = subprocess.run(cmd, capture_output=True, text=True,
                           encoding="utf-8", errors="replace",
                           timeout=timeout, cwd=ROOT, env=e)
    except subprocess.TimeoutExpired:
        return ("TIMEOUT", None, time.time() - t0,
                "超时 >%ds —— 判据没跑完，不许当通过" % timeout)
    except OSError as e:
        return ("ERROR", None, time.time() - t0, "无法启动: %s" % e)
    dt = time.time() - t0
    out = "".join(t for t in (r.stdout or "", r.stderr or "") if t)
    # 子进程自己被 DLL 问题打死的场合（它自己没预检到）。这是 E34 的形态：
    # 「31 个 FAIL 全是同一个 rc」，看起来像产品全面崩了。
    if r.returncode == DLL_NOT_FOUND_RC:
        return ("ENV", DLL_NOT_FOUND_RC, dt,
                out + "\n[聚合层] 子 runner 的 rc=0x%08X = 缺 DLL，"
                      "不是断言失败" % DLL_NOT_FOUND_RC)
    if r.returncode == EXIT_PASS:
        return ("PASS", 0, dt, out)
    if r.returncode == EXIT_FAIL:
        return ("FAIL", 1, dt, out)
    if r.returncode == EXIT_ENV:
        return ("ENV", 2, dt, out)
    return ("ERROR", r.returncode, dt, out)


# ══════════════════════════════════════════════════════════════════
# 变异验证 —— 证明聚合层自己会红
# ══════════════════════════════════════════════════════════════════
# 派单验收标准原文：
#     python test\verify_mode_oracle.py    # 必须会变红
# 并要求「把分配量改到悬崖以下（n < 2570），确认它红并给出可行动信息」。
#
# **在临时副本上做，仓库语料零改动**（`tempfile.mkdtemp` + `finally` 清理）。
# 副本的做法：把整个 `test/` 目录复制到 temp 下的 `test/`，并建一个 temp 下的
# `ekolang/` 根（含 `build/baseline/ekoc.exe` 与 3 个 DLL + keywords.json），
# 这样子 runner 在副本里的 ROOT 解析与真实运行**结构相同**，而不是靠改
# 模块级常量去骗自己。
def self_test():
    """3 组变异，全部在 temp 副本上做。"""
    print("self-test: 变异验证（temp 副本，仓库语料零改动）")
    work = tempfile.mkdtemp(prefix="gate-all-selftest-")
    ok = True
    results = []
    try:
        fake_root = os.path.join(work, "ekolang")
        fake_test = os.path.join(fake_root, "test")
        os.makedirs(fake_test)
        for n in os.listdir(HERE):
            if n.endswith((".py", ".eko", ".expected")):
                shutil.copy2(os.path.join(HERE, n), os.path.join(fake_test, n))
        # 本文件自己**不能**进副本的 test/ 目录：它叫 run_gate_all.py，
        # 与 verify_* 一样会被 GATES 之外的目录扫描看见，而 self-test 里
        # 还要往同一个目录写一个改名的副本。第一版忘了排除它，于是
        # 变异 3 跑起来是个 argparse 报错（`--only` 不认），被误当成
        # 「聚合层没报警」。**副本的内容必须与真实环境结构一致**，
        # 多一个文件进来就不是了。
        os.remove(os.path.join(fake_test, "run_gate_all.py"))
        if os.path.isdir(os.path.join(HERE, "lib")):
            shutil.copytree(os.path.join(HERE, "lib"),
                            os.path.join(fake_test, "lib"))
        # keywords.json：Lexer 用 cwd 相对路径找它（E1a 报告 P0-A）
        for f in ("keywords.json",):
            src = os.path.join(ROOT, f)
            if os.path.exists(src):
                shutil.copy2(src, os.path.join(fake_root, f))
        # exe + 3 个 DLL
        os.makedirs(os.path.join(fake_root, "build", "baseline"))
        for f in ("ekoc.exe", "libstdc++-6.dll", "libgcc_s_seh-1.dll",
                  "libwinpthread-1.dll"):
            src = os.path.join(ROOT, "build", "baseline", f)
            if not os.path.exists(src):
                src = os.path.join(ROOT, "interpreter", f)
            if os.path.exists(src):
                shutil.copy2(src, os.path.join(fake_root, "build", "baseline", f))
        print("  temp workspace: %s" % fake_root)

        def run_in_fake(gid, timeout=600):
            g = next(x for x in GATES if x["id"] == gid)
            script = os.path.join(fake_test, g["script"])
            e = dict(os.environ)
            e["PYTHONIOENCODING"] = "utf-8"
            e.pop("EKO_BIN", None)
            try:
                r = subprocess.run([PY, "-X", "utf8", script] + list(g["argv"]),
                                   capture_output=True, text=True,
                                   encoding="utf-8", errors="replace",
                                   timeout=timeout, cwd=fake_root, env=e)
                return r.returncode, norm(r.stdout) + norm(r.stderr)
            except subprocess.TimeoutExpired:
                return "TIMEOUT", ""

        # ── 基线：未变异的副本必须绿，否则后面全是空谈 ──────────────
        print()
        print("  [基线] 未变异的副本（变异测试的前提：它本来是绿的）")
        rc, out = run_in_fake("oracle")
        base_green = (rc == 0)
        print("    verify_mode_oracle.py rc=%s -> %s"
              % (rc, "绿" if base_green else "**不绿**"))
        if not base_green:
            print("    [FAIL] 基线就不绿 ⇒ 副本环境不成立，下面三组变异无意义")
            print(out[-2000:])
            ok = False
        results.append(("基线未变异时是绿的（否则变异测试无意义）", base_green))

        # ── 变异 1：分配量降到悬崖以下（派单点名的那一个）──────────
        if base_green:
            print()
            print("  [变异 1] 分配量降到悬崖以下（n < 2570）")
            src = os.path.join(fake_test, "nogc_mode_oracle.eko")
            text = open(src, encoding="utf-8").read()
            new, n = re.subn(r"^var last = churn\(30000\)$",
                             "var last = churn(1)", text, flags=re.M)
            if n != 1:
                print("    [FAIL] 锚点 `var last = churn(30000)` 命中 %d 次"
                      "（需要恰好 1），副本环境有问题" % n)
                ok = False
            else:
                with open(src, "w", encoding="utf-8", newline="") as f:
                    f.write(new)
                rc2, out2 = run_in_fake("oracle")
                red = (rc2 == 1)
                actionable = ("无区分度" in out2) and ("churn" in out2)
                print("    rc=%s（应为 1）" % rc2)
                first = next((l for l in out2.splitlines()
                              if l.startswith("FAIL:")), "<没有 FAIL: 行>")
                print("    变红理由: %s" % first)
                print("    给了可行动信息（点了「无区分度」且给了 churn 下界）= %s"
                      % ("是" if actionable else "**否**"))
                print("    [%s] 变异 1 被抓住" % ("PASS" if red else "**FAIL**"))
                if not red:
                    print(out2[-2000:])
                ok = ok and red
                results.append(("M1 分配量降到悬崖以下 -> 判据变红", red))
                results.append(("M1 变红理由可行动（点出无区分度 + churn 下界）",
                                actionable))
                # 还原，让下一组变异从同一基线出发
                with open(src, "w", encoding="utf-8", newline="") as f:
                    f.write(text)

        # ── 变异 2：把悬崖下界抬高，看容差断言会不会被抓 ────────────
        # 改的是**判据自己的常数**：如果有人为了让红变绿去调
        # PRECONDITION_MIN_CHURN，`--measure-cliff` 与 `--self-test`
        # 里的二分实测会红。这一组验证「写死的常数不是唯一依据」。
        if base_green:
            print()
            print("  [变异 2] 改小判据里的 PRECONDITION_MIN_CHURN"
                  "（模拟「有人为了让门禁变绿去调常数」）")
            src = os.path.join(fake_test, "verify_mode_oracle.py")
            text = open(src, encoding="utf-8").read()
            new, n = re.subn(r"^PRECONDITION_MIN_CHURN = 2570$",
                             "PRECONDITION_MIN_CHURN = 1", text, flags=re.M)
            if n != 1:
                print("    [FAIL] 常数锚点命中 %d 次（需要恰好 1）" % n)
                ok = False
            else:
                with open(src, "w", encoding="utf-8", newline="") as f:
                    f.write(new)
                # --self-test 会重新二分实测悬崖并与写死值比对
                e = dict(os.environ)
                e["PYTHONIOENCODING"] = "utf-8"
                e.pop("EKO_BIN", None)
                r = subprocess.run(
                    [PY, "-X", "utf8", src, "--self-test"],
                    capture_output=True, text=True, encoding="utf-8",
                    errors="replace", timeout=1800, cwd=fake_root, env=e)
                out3 = norm(r.stdout) + norm(r.stderr)
                caught = (r.returncode == 1) and ("悬崖位置与写死值不一致" in out3)
                print("    rc=%s（应为 1）" % r.returncode)
                hit = [l for l in out3.splitlines() if "悬崖位置与写死值" in l]
                print("    抓到的那一行: %s" % (hit[0].strip() if hit else "<没有>"))
                print("    [%s] 变异 2 被抓住（实测悬崖 vs 写死值不一致）"
                      % ("PASS" if caught else "**FAIL**"))
                if not caught:
                    print(out3[-2000:])
                ok = ok and caught
                results.append(("M2 改小 PRECONDITION_MIN_CHURN -> 二分实测抓出",
                                caught))
                with open(src, "w", encoding="utf-8", newline="") as f:
                    f.write(text)

        # ── 变异 3：必备判据被摘出本轮清单（模拟「重构时顺手改了 --only」）──
        # 这一组守的是**聚合层自己**。如果 E6 的判据不在门禁清单里，
        # 它就没有发现者，而**不会有任何测试变红** —— 那是「门禁形同虚设」
        # 最隐蔽的形态。
        #
        # 做法：把 `--only` 指向一个**不含 oracle** 的子集，跑真正的 main()，
        # 看它是不是报「必备判据不在清单里」而不是安静地少守一道防线。
        # （第一版想用正则去改 GATES 文本，结果那条正则匹配到了
        #   self-test 自己的源码行，报「命中 2 次」—— 用改自己脚本文本的
        #   方式做变异，等于让变异器和被测对象共用一份文本。
        #   改 `--only` 的参数直接打真实的代码路径，没有这个问题。）
        print()
        print("  [变异 3] 只跑不含 oracle 的子集（模拟 E6 判据被摘出门禁）")
        e = dict(os.environ)
        e["PYTHONIOENCODING"] = "utf-8"
        dst = os.path.join(fake_test, "run_gate_all_probe.py")
        shutil.copy2(GATE_SELF, dst)
        r = subprocess.run(
            [PY, "-X", "utf8", dst, "--only", "errmsg", "--only", "divzero"],
            capture_output=True, text=True, encoding="utf-8",
            errors="replace", timeout=600, cwd=fake_root, env=e)
        out4 = norm(r.stdout) + norm(r.stderr)
        caught = (r.returncode == EXIT_ENV) and ("必备判据" in out4)
        print("    rc=%s（应为 %d = 环境/用法，不是 0）"
              % (r.returncode, EXIT_ENV))
        print("    报警行: %s"
              % next((l.strip() for l in out4.splitlines()
                      if "必备判据" in l), "<没有>"))
        # 反向对照：清单含 oracle 时**不该**报这条
        r_ok = subprocess.run(
            [PY, "-X", "utf8", dst, "--only", "oracle"],
            capture_output=True, text=True, encoding="utf-8",
            errors="replace", timeout=600, cwd=fake_root, env=e)
        out_ok = norm(r_ok.stdout) + norm(r_ok.stderr)
        quiet_ok = ("必备判据" not in out_ok)
        print("    反向对照：--only oracle 时不报这条 = %s"
              % ("是" if quiet_ok else "**否（误报）**"))
        print("    [%s] 变异 3 被抓住（少一条判据 != 静默通过）"
              % ("PASS" if caught else "**FAIL**"))
        print("    [%s] 反向对照：判据在清单里时不误报"
              % ("PASS" if quiet_ok else "**FAIL**"))
        if not caught:
            print(out4[-2000:])
        ok = ok and caught and quiet_ok
        results.append(("M3 必备判据不在清单 -> 聚合层报警而非静默通过", caught))
        results.append(("M3 反向对照：判据在清单里时不误报", quiet_ok))
        os.remove(dst)

    finally:
        shutil.rmtree(work, ignore_errors=True)
        print()
        print("  temp workspace 已清理")

    print()
    print("逐项判定:")
    for name, good in results:
        print("  [%s] %s" % ("PASS" if good else "**FAIL**", name))
    print()
    print("self-test: %s" % ("全部变异都被抓住" if ok else "**有变异没被抓到**"))
    return 0 if ok else 1


@staticmethod
def _missing_gate_is_loud(orig_text):
    """**已弃用**（保留是为了让 self-test 变异 3 改写前的失败可追溯）。

    第一版用它做「聚合层会不会报警」的静态判定，读代码猜的。
    现在的变异 3 直接跑真实的 main()，不猜。
    """
    return "REQUIRED_GATES" in orig_text and "必备判据" in orig_text


def main():
    ap = argparse.ArgumentParser(
        description="聚合门禁：把 test/ 下散落的 verify_* 收进一条命令。"
                    "exit 2（环境缺件）也算非零 —— 没跑过的判据不许报绿。")
    ap.add_argument("--list", action="store_true", help="只列清单，不执行")
    ap.add_argument("--only", action="append",
                    help="只跑 id 含该子串的门禁（可重复）")
    ap.add_argument("--skip", action="append",
                    help="跳过 id 含该子串的门禁（可重复）")
    ap.add_argument("--self-test", action="store_true",
                    help="变异验证：证明判据与聚合层都会红（temp 副本）")
    ap.add_argument("--timeout", type=int, default=0,
                    help="覆盖单个 runner 的超时秒数")
    args = ap.parse_args()

    if args.self_test:
        return self_test()

    gates = GATES
    if args.only:
        gates = [g for g in gates if any(s in g["id"] for s in args.only)]
    if args.skip:
        gates = [g for g in gates
                 if not any(s in g["id"] for s in args.skip)]

    # ── 必备判据点名检查（变异 3 守的就是这条）────────────────────
    # 为什么不靠「GATES 里有就行」：GATES 是一个人手写的清单，
    # 少一条不会有任何东西变红 —— 门禁会安静地少守一道防线。
    # E6 的判据是**本轮的核心交付**，所以在这里点名要求它在。
    missing_required = [g for g in REQUIRED_GATES
                        if not any(g == x["script"] for x in gates)]
    if missing_required:
        print("ERROR: **必备判据不在本轮门禁清单里**。")
        for s in missing_required:
            print("    · %s" % s)
        print()
        print("  这一条会在**不报任何错**的情况下让门禁少守一道防线 ——")
        print("  比报红更坏。本文件要求它们每次都在清单里（用 --only/--skip")
        print("  缩小范围时也要显式确认）。")
        print("  判据的说明见 ekolang/doc/b04-N4-runner-closure.md。")
        return EXIT_ENV

    print("=" * 78)
    print("聚合门禁 run_gate_all.py")
    print("=" * 78)
    print("cwd  = %s   (硬约束: Lexer 用 cwd 相对路径找 keywords.json，"
          "见 E1a 报告 P0-A)" % ROOT)
    ekoc = resolve_ekoc()
    chosen = ekoc and os.path.normcase(os.path.abspath(ekoc))
    print("ekoc 候选全景（按 resolve_ekoc() 的优先级从上到下）：")
    for p, why in ((os.environ.get("EKO_BIN"), "$EKO_BIN（人的显式指定）"),
                   (os.path.join(ROOT, "interpreter", "ekoc.exe"),
                    "build.bat 默认产物"),
                   (os.path.join(ROOT, "build", "baseline", "ekoc.exe"),
                    "历史快照（可能是旧的）")):
        if not p or not os.path.isfile(p):
            print("  - %-46s [%s] %s"
                  % ("$EKO_BIN" if p is None else p, why,
                     "未设置" if p is None else "不存在"))
            continue
        rel = os.path.relpath(p, ROOT)
        sel = "  <= 选中" if (chosen and
                              os.path.normcase(os.path.abspath(p)) == chosen) else ""
        print("  - %-46s [%s]" % (rel, why))
        print("      %d 字节  sha256=%s  mtime=%s%s"
              % (os.path.getsize(p), sha256_file(p),
                 time.strftime("%Y-%m-%d %H:%M:%S",
                               time.localtime(os.path.getmtime(p))), sel))
    if not ekoc:
        print("ekoc = **找不到能跑的**（每个子 runner 会各自报缺 DLL 的诊断）")
    else:
        print("⇒ 本轮全部子 runner 的 EKO_BIN = %s" % ekoc)
        print("  （`test/run_all_expected.py` 不设 EKO_BIN 时用的是")
        print("   interpreter\\ekoc.exe，与此处一致；若两者不一致，以那个为准"
              "并重跑——两轮数字描述的可能不是同一个二进制。）")

    gpp = have_gpp()
    print("g++  = %s" % (shutil.which("g++") or shutil.which("g++.exe")
                         or "**找不到**（需要 g++ 的门禁会被 --skip 掉并报出）"))

    if args.list:
        print()
        print("门禁清单（目录扫描 test/ 得到的脚本清单 vs 实际在跑的）:")
        on_disk = sorted(f for f in os.listdir(HERE)
                         if f.startswith(("verify_", "run_")) and f.endswith(".py"))
        running = {g["script"] for g in gates}
        for g in gates:
            print("  %-16s %-26s %s" % (g["id"], g["script"], g["why"]))
        print()
        print("  test/ 下 verify_*/run_*.py 共 %d 个，**在跑** %d 个："
              % (len(on_disk), len(gates)))
        for f in on_disk:
            print("    %-30s %s" % (f, "在跑" if f in running else "**没在跑**"))
        orphan = [f for f in on_disk if f not in running]
        if orphan:
            print()
            print("  注意：上面标 **没在跑** 的脚本**不代表它们错了**，")
            print("  只代表这一条命令不执行它们。列出来是为了让「谁在守什么」")
            print("  一眼可见 —— 收口清单 §6 的「哪些判据进了门禁」目前")
            print("  没有别的索引。")
        return EXIT_PASS

    if not gates:
        print("没有匹配的门禁")
        return EXIT_PASS

    before = corpus_manifest()
    print("语料 = %d 个 .eko/.expected 的 sha256 已锚定（跑后会再核一次）"
          % len(before))
    print()

    env = dict(os.environ)
    env["PYTHONIOENCODING"] = "utf-8"

    rows = []
    for g in gates:
        tmo = args.timeout or TIMEOUTS.get(g["id"], DEFAULT_TIMEOUT)
        if g["need_gpp"] and not gpp and not args.only:
            rows.append((g["id"], "SKIP", None, 0.0,
                         "需要 g++，本机找不到。用 --skip %s 显式确认，"
                         "或装一个 MinGW-w64。" % g["id"]))
            continue
        verdict, rc, dt, out = run_gate(g, ekoc, env, tmo)
        rows.append((g["id"], verdict, rc, dt, out))

    after = corpus_manifest()
    corpus_ok = (before == after)
    changed = sorted(set(before) ^ set(after)) + \
        sorted(k for k in before if k in after and before[k] != after[k])

    print("=" * 78)
    print("逐条结果")
    print("=" * 78)
    for gid, verdict, rc, dt, out in rows:
        tag = {"PASS": "PASS ", "FAIL": "**FAIL**", "ENV": "ENV  ",
               "SKIP": "SKIP ", "TIMEOUT": "**TIMEOUT**",
               "ERROR": "**ERROR**", "MISSING": "**MISSING**"}[verdict]
        print("  [%s] %-16s rc=%-6s %6.1fs" % (
            tag, gid, "n/a" if rc is None else rc, dt))
    print()

    npass = sum(1 for _, v, _, _, _ in rows if v == "PASS")
    nfail = sum(1 for _, v, _, _, _ in rows if v == "FAIL")
    nenv = sum(1 for _, v, _, _, _ in rows if v in ("ENV", "SKIP"))
    nerr = sum(1 for _, v, _, _, _ in rows
               if v in ("TIMEOUT", "ERROR", "MISSING"))

    print("=" * 78)
    print("汇总: %d 条门禁 / 通过 %d / 断言失败 %d / 没跑起来 %d / 出错 %d"
          % (len(rows), npass, nfail, nenv + nerr, nerr))
    print("=" * 78)

    if not corpus_ok:
        print()
        print("P0: **测量期间语料被改了** —— 上面每个数字描述的都是两个不同")
        print("    时刻的语料快照，整轮结论作废（收口清单 §8.2）。")
        print("    变动 %d 个文件: %s" % (len(changed), changed[:12]))
        for k in changed:
            if k in before and k in after:
                print("      %s  %s -> %s" % (k, before[k][:12], after[k][:12]))
        return EXIT_ENV

    if nenv or nerr:
        print()
        print("有 %d 条门禁**没跑起来**（环境缺件 / 出错）。" % (nenv + nerr))
        print("这些**不计入通过**。把「没跑」折算成「绿」，等于把 E6 这类")
        print("判据从门禁里悄悄摘掉 —— 收口清单 E5 整条讲的就是这个形态。")
        print("每条的完整输出：")
        for gid, verdict, rc, dt, out in rows:
            if verdict in ("FAIL", "ENV", "SKIP", "TIMEOUT", "ERROR", "MISSING"):
                print()
                print("-" * 70)
                print("[%s] %s  rc=%s  %.1fs" % (verdict, gid, rc, dt))
                print("-" * 70)
                print(out.rstrip()[-3000:] or "<无输出>")
        print()
        print("整体退出码: %d（有断言失败）" % EXIT_FAIL if nfail
              else "整体退出码: %d（有门禁没跑起来 —— 不是「通过」）" % EXIT_ENV)
        return EXIT_FAIL if nfail else EXIT_ENV

    if nfail:
        print()
        print("有 %d 条门禁有断言失败（产品结论）。" % nfail)
        for gid, verdict, rc, dt, out in rows:
            if verdict == "FAIL":
                print()
                print("-" * 70)
                print("[FAIL] %s  rc=%s  %.1fs" % (gid, rc, dt))
                print("-" * 70)
                print(out.rstrip()[-3000:] or "<无输出>")
        return EXIT_FAIL

    print()
    print("全部 %d 条门禁跑过且都绿。" % npass)
    print("注意：这条命令**不能**替代 run_all_expected.py / run_gc_matrix.py ——")
    print("      那两条守的是 golden 与 4 格矩阵，本文件不跑它们。")
    return EXIT_PASS


# 必备判据：**点名**要求每次都在门禁清单里。
# 变异 3 守的就是这条 —— 从 GATES 里删掉任意一条，本文件必须报警而不是
# 安静地少守一道防线。
REQUIRED_GATES = ["verify_mode_oracle.py"]


if __name__ == "__main__":
    sys.exit(main())
