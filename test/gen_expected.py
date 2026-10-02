#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Regenerate a .expected baseline by running the VM and capturing raw bytes.

PowerShell's Out-String round-trips text through the console codepage, which
mangles CJK (and drops the trailing byte of multi-byte sequences). This writes
the subprocess' stdout straight to disk as UTF-8, so the baseline is exactly
what the program printed.

默认**只允许新建** .expected;已存在时必须显式 `--force` 才覆盖。

═══════════════════════════════════════════════════════════════════════════
为什么「先跑、后查 rc、最后才写」不能省（2026-10-02 实测事故）
═══════════════════════════════════════════════════════════════════════════

本脚本旧版的顺序是：**无条件写文件 → 打印 exit → 非零才 exit 1**。
于是 `--force` 成了唯一闸门，而它**根本不查 rc**：

    程序失败 + 该用例已有一份好基线
      → stdout 往往是空的（错误全在 stderr）
      → 好基线被覆盖成 0 字节
      → **exit=1 是在写完之后才报的，数据已经没了**

复核线在沙箱里量到的正是这个：golden 从 25 字节变成 0 字节，VERDICT: DESTROYED。
同仓库的 `mkexpected.py` 做对了 —— 它 `if v.returncode != 0: continue` 在写之前
就把这一轮跳过了。本脚本现在照抄那个顺序，不是发明新方案。

四道闸，按执行顺序：

  闸 1  已存在且没有 --force   → 拒绝，**不跑 VM**（照旧，只是顺序前移）
  闸 2  程序退出码非零        → 拒绝写入，一个字节都不碰
  闸 3  归一后输出为空        → 拒绝写入（见下）
  闸 4  写盘方式              → 先写同目录临时文件，再 os.replace 原子换名；
                                覆盖前留一份 `<name>.expected.bak`，可 `--restore` 回滚

闸 3 的依据（实测扫描，不是估计）：本仓库 106 份 `.expected` **没有一份是 0 字节**。
一份空基线对门禁毫无信息量，却会让「跑挂了」和「程序就是不打印」变成同一件事，
所以宁可拒绝让人去看一眼。这里刻意**不给逃逸开关** —— 加一个
`--allow-empty` 等于把闸 2/3 重新变成「要手敲才生效」，那正是本脚本要消灭的东西。

退出码： 0 = 写成了 / 明确什么都不用改
        2 = **拒绝，磁盘上一个字节都没变**（新增的可区分码，便于脚本判定）
        1 = 运行环境出错（找不到 exe 之类）
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))
# 与 run_all_expected.py:38 同一取值口径:EKO_BIN 优先,其次 interpreter/ekoc.exe。
# (原实现写死 interpreter/ekoc.exe,是全仓唯一不能换被测二进制的 runner。)
EKO = os.environ.get("EKO_BIN") or os.path.join(ROOT, "interpreter", "ekoc.exe")

RC_OK = 0
RC_REFUSED = 2
RC_ENV = 1


def say(s):
    sys.stdout.buffer.write(s.encode("utf-8") + b"\n")


def sha_bytes(b):
    return hashlib.sha256(b).hexdigest()[:16]


def atomic_write(path, data):
    """先写同目录临时文件，再 os.replace。

    为什么不能直接 open(path,'wb').write(data)：写到一半崩了（磁盘满、被 Ctrl-C、
    编码异常）会留下**截断的基线** —— 那比没有基线更坏，因为它看起来是合法的。
    os.replace 在同一文件系统上是原子的，读者要么看到旧内容，要么看到新内容。
    """
    fd, tmp = tempfile.mkstemp(dir=HERE, prefix=".expected-", suffix=".tmp")
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)
        tmp = None
    finally:
        if tmp is not None and os.path.exists(tmp):
            os.remove(tmp)


def restore(dst):
    bak = dst + ".bak"
    if not os.path.exists(bak):
        say("没有可回滚的备份：%s" % os.path.basename(bak))
        return RC_REFUSED
    before = sha_bytes(open(dst, "rb").read()) if os.path.exists(dst) else "(不存在)"
    shutil.copy2(bak, dst)
    say("已回滚：%s" % os.path.basename(dst))
    say("  回滚后 sha256[:16] = %s" % sha_bytes(open(dst, "rb").read()))
    say("  回滚前 sha256[:16] = %s" % before)
    say("  （备份仍留在 %s，确认无误后可自行删除）" % os.path.basename(bak))
    return RC_OK


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="用 VM 实跑生成 test/<name>.expected(默认拒绝覆盖已有基线)",
        epilog="覆盖已有 .expected 必须显式加 --force。golden 是门禁里唯一"
               "人工审过的真相,误覆盖等于把当前行为固化成正确。"
               "程序退出码非零时**拒绝写入**,不管有没有 --force。")
    ap.add_argument("name", help="用例名,可省略 .eko 后缀")
    ap.add_argument("--force", action="store_true",
                    help="允许覆盖已存在的 .expected(默认拒绝并退出 2)。"
                         "注意:它**不能**覆盖闸 2/3 —— 程序跑挂了照样不写")
    ap.add_argument("--restore", action="store_true",
                    help="不跑程序,把 <name>.expected 恢复成上一次 --force 前的 .bak")
    args = ap.parse_args(argv)

    if not os.path.exists(EKO):
        say("找不到被测二进制：%s" % EKO)
        return RC_ENV

    name = args.name if args.name.endswith(".eko") else args.name + ".eko"
    src = os.path.join(HERE, name)
    dst = os.path.join(HERE, name[:-4] + ".expected")

    if args.restore:
        return restore(dst)

    if not os.path.exists(src):
        say("找不到用例：%s" % src)
        return RC_ENV

    existed = os.path.exists(dst)

    # ── 闸 1：已存在且没 --force —— 在跑 VM 之前就拒绝 ──────────────────
    if existed and not args.force:
        say("拒绝覆盖已有 %s" % dst)
        say("         确认新输出确实正确后，显式加 --force 重跑。")
        say("         （本次没有运行 VM，也没有碰这个文件）")
        return RC_REFUSED

    # ── 跑一次 ─────────────────────────────────────────────────────────
    try:
        r = subprocess.run([EKO, "--no-cache", src], capture_output=True, timeout=120)
    except subprocess.TimeoutExpired:
        say("拒绝写入：VM 跑满 120s 没返回。")
        say("         %s 原封不动。" % os.path.basename(dst))
        return RC_REFUSED

    out = r.stdout.replace(b"\r\n", b"\n").replace(b"\r", b"\n")

    # ── 闸 2：退出码非零 —— 一个字节都不写 ─────────────────────────────
    # 这是本轮修的那一条。旧版在这里之前就已经把 out 写进去了。
    if r.returncode != 0:
        say("=" * 72)
        say("拒绝写入：程序退出码 %d（非零）。" % r.returncode)
        say("=" * 72)
        say("这个用例现在是**跑挂的**。旧版脚本在报错之前就已经把 stdout 写进")
        say("基线了，于是错误输出（往往是空的）被固化成黄金，门禁从此全绿 ——")
        say("所以这里必须在写之前拦住。")
        if existed:
            say("")
            say("已存在的基线保持原样：%s" % os.path.basename(dst))
            say("  大小 = %d 字节   sha256[:16] = %s"
                % (os.path.getsize(dst), sha_bytes(open(dst, "rb").read())))
            say("  新输出本应是 %d 字节 —— 差值 %+d"
                % (len(out), len(out) - os.path.getsize(dst)))
        else:
            say("")
            say("（本用例此前没有基线，仍然不会有。）")
        if out:
            say("")
            say("--- 本次 stdout（前 800 字节，仅供诊断，未落盘）---")
            sys.stdout.buffer.write(out[:800] + b"\n")
        err = r.stderr.decode("utf-8", "replace")
        if err.strip():
            say("--- stderr（前 800 字节）---")
            sys.stdout.buffer.write(r.stderr[:800] + b"\n")
        say("")
        say("先修好程序再来生成基线。磁盘状态：未改动。")
        return RC_REFUSED

    # ── 闸 3：归一后为空 ───────────────────────────────────────────────
    if not out:
        say("拒绝写入：退出码是 0，但输出 0 字节。")
        say("         全仓 106 份既有基线没有一份是空的，所以空基线几乎总是")
        say("         「跑挂了 / 打印写错了」的另一种表现，而不是真需求。")
        if existed:
            say("         已存在的基线保持原样（%d 字节）。" % os.path.getsize(dst))
        say("         如果这个用例真的什么都不打印，改测试程序，别改基线。")
        return RC_REFUSED

    # ── 闸 4：备份 + 原子替换 ──────────────────────────────────────────
    if existed:
        old = open(dst, "rb").read()
        if old == out:
            say("无变化：%s（%d 字节，sha256[:16] = %s）"
                % (os.path.basename(dst), len(out), sha_bytes(out)))
            return RC_OK
        shutil.copy2(dst, dst + ".bak")
        say("已备份原基线 -> %s（%d 字节，sha256[:16] = %s）"
            % (os.path.basename(dst + ".bak"), len(old), sha_bytes(old)))
        say("  后悔了用：  python %s %s --restore"
            % (os.path.basename(os.path.abspath(__file__)), name[:-4]))

    atomic_write(dst, out)
    say("已写入 %s（%d 字节，sha256[:16] = %s）"
        % (os.path.basename(dst), len(out), sha_bytes(out)))
    if existed:
        say("  ⚠ 覆盖了旧基线。门禁下一次会拿新基线当真相，")
        say("    如果这份输出其实是错的，用上面的 --restore 回滚。")
    say("  ⚠ 覆盖已有基线不会更新 .expected-manifest.json，")
    say("    清单校验会因此报「哈希不符」，需要走 --amend 留痕。")
    return RC_OK


if __name__ == "__main__":
    sys.exit(main())