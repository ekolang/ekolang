#!/usr/bin/env python3
# -*- coding: utf-8 -*-
r"""verify_with_freshness.py — 新鲜度门禁 + 测试，绑成一步

    为什么需要这个，而不是让每个人自己记得先查再跑
    ----------------------------------------------------
    实测 2026-10-01：我在 00:32:28 用 build.bat 编完 ekoc.exe，00:33:06 有
    别的 session 改了 interpreter\vm\VMOptimized.hpp，于是
    test\run_all_expected.py 报「75 cases: 75 passed」——而那一刻二进制比
    源码旧 40 秒。**那个绿是假的**，而它长得跟真绿一模一样。

    这不是假设，是这条流水线上默认会发生的事：仓库里有多个 session 同时改
    源码。「先 build 再 check 再 test」这三步只要是三个独立命令，中间就有
    一个窗口，窗口里别人一改就白跑。所以门禁和测试必须在**同一个进程**里
    连着做，中间不给别人插队的机会。

    为什么不改 test\run_all_expected.py
    ----------------------------------
    它是多条线共用的，原则上不许动。这里只在它外面包一层，不碰它一个字节。
    独立门禁 tools\check_build_freshness.py 仍然是权威判据；本脚本只是
    「先判、再跑、且拒绝在陈旧时跑出无意义的绿」。

用法
----
    python tools\verify_with_freshness.py                 # 新鲜则跑 vm 套件
    python tools\verify_with_freshness.py -- --target both
    python tools\verify_with_freshness.py -- --filter chan # -- 之后原样转交
    python tools\verify_with_freshness.py --no-run        # 只查不跑

退出码
------
    0  新鲜，且测试全过
    1  陈旧（**拒绝跑测试**）/ 跑完了但有用例失败
    2  查不了，或测试脚本本身没跑起来
"""

import argparse
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
RUN_ALL = os.path.join(ROOT, "test", "run_all_expected.py")

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except AttributeError:
    pass

sys.path.insert(0, HERE)
import check_build_freshness as _fresh           # noqa: E402


def say(*a):
    print(*a, flush=True)


def main():
    ap = argparse.ArgumentParser(
        description="新鲜度门禁 + 测试。-- 之后的参数原样转交给 run_all_expected.py")
    ap.add_argument("--no-run", action="store_true", help="只做新鲜度检查，不跑测试")
    ap.add_argument("rest", nargs=argparse.REMAINDER,
                    help="-- 之后原样转交（建议用 -- 分隔）")
    args = ap.parse_args()

    rest = args.rest
    if rest and rest[0] == "--":
        rest = rest[1:]

    exe = _fresh.find_ekoc()
    t0 = time.time()

    # ── 第一步：判新鲜度。查不了就当不合格，不当通过。──
    status, payload = _fresh.check(exe)
    say("=" * 74)
    say("步骤 1/2  构建新鲜度")
    say("=" * 74)
    if "exe_sha256" in payload:
        say("  被测二进制: %s" % payload["exe"])
        say("  sha256    : %s" % payload["exe_sha256"])
    if status != "fresh":
        say("")
        say(_fresh.report(payload, status).split("=" * 74)[-2].strip())
        say("")
        say("**拒绝执行测试。**在陈旧二进制上跑出来的绿不证明当前源码，")
        say("报出去只会把「没验证」说成「验证过了」。")
        say("  重编: build.bat")
        return 2 if status == "unknown" else 1
    say("  %d 个源文件，exe 不比任何一个旧 -> 新鲜" % payload.get("source_count", 0))

    if args.no_run:
        say("")
        say("--no-run：只查不跑，exit 0。")
        return 0

    if not os.path.exists(RUN_ALL):
        say("FATAL: 找不到 %s —— 门禁无法执行它声称在守护的测试。" % RUN_ALL)
        return 2

    # ── 第二步：紧贴着跑，中间不做别的事。──
    say("")
    say("=" * 74)
    say("步骤 2/2  测试（新鲜度已判过，间隔 %.0f 秒）" % (time.time() - t0))
    say("=" * 74)
    cmd = [sys.executable, RUN_ALL] + rest
    say("  $ " + " ".join(cmd[1:]))
    say("")
    rc = subprocess.call(cmd, cwd=ROOT)
    say("")
    say("=" * 74)
    say("新鲜度 通过（但请注意：这是开始时判的，%d 秒前）" % int(time.time() - t0))
    say("测试     run_all_expected.py exit=%d" % rc)
    if rc == 0:
        say("结论: 绿，且二进制是这轮开始时新鲜的。")
    else:
        say("结论: 红的，且二进制是这轮开始时新鲜的（失败是真实的失败）。")
    say("=" * 74)
    return rc


if __name__ == "__main__":
    sys.exit(main())
