#!/usr/bin/env python3
# -*- coding: utf-8 -*-
r"""check_build_freshness.py — 「被测的二进制比源码旧」门禁

    问题不是「测试挂了」，是「测试通过了但什么都没证明」。
    `test/run_all_expected.py:38` 拿 `interpreter/ekoc.exe` 去跑，判据是
    「rc==0 且 stdout 逐字节匹配 .expected」。只要这个 exe 比源码旧，
    这个「通过」就证明的是**旧代码**。它不会响、不会红、不会有人发现 ——
    绿色的 74/74 本身就是最强的假信号：它让人以为改动被验证过了。

    实测踩到的那一次（2026-09-30 → 10-01）：
        interpreter/ekoc.exe            09-30 23:00:58
        BytecodeFile.hpp                09-30 23:45   ← 之后
        Compiler.hpp                    09-30 23:48
        SemanticAnalyzer.hpp            09-30 23:55
        Interpreter.hpp                 09-30 23:57
        EscapeSummary.hpp               10-01 00:10
    6 个文件比 exe 新，`run_all_expected.py` 报 74/74 测的是 8 小时前的代码。
    同一份源码自己编一份，74/74 也过 —— 所以「源码没问题」和「你的绿是假的」
    两件事同时成立，**只有门禁能把后者挡下来**。

判据
----
    exe 的 mtime  >=  所有参与构建的源文件的 mtime   → 新鲜，exit 0
    任一源文件比 exe 新                            → 陈旧，exit 1，并列出到底是哪几个

为什么不用「exe 的 sha256 对不上某张表」
------------------------------------
sha256 只能告诉你「这个 exe 是不是这一份源码编的」，前提是**先有一张可信的
表**。而这张表只能由构建过程自己写（`build.bat` 每次编完落一份）。在那之前
拿不到表，于是退化成 mtime 比对。mtime 是**下界**：它可能把「内容没变的
touch」误报成陈旧（吵，但不会放过真的陈旧），不会把「真的陈旧」误报成新鲜。
门禁宁可吵不可漏 —— 漏一次就是一轮无效的验证。

用法
----
    python tools\check_build_freshness.py              # 查默认 ekoc.exe
    python tools\check_build_freshness.py --json       # 机器可读
    python tools\check_build_freshness.py --exe <别的 exe>
    python tools\check_build_freshness.py --quiet      # 只在失败时输出

退出码（与 tools/ci_check.py 的约定一致，好在同一门禁里串联）
--------------------------------------------------------
    0  新鲜
    1  陈旧 —— 源码比 exe 新，本轮验证无效
    2  查不了（找不到 exe / 源目录不存在）—— 框架层问题，不是「通过」
"""

import argparse
import hashlib
import json
import os
import sys
import time

# 控制台默认 GBK，中文直接 write() 会 UnicodeEncodeError。
# 输出是给人看的摘要，不能因为编码问题丢字，所以强制 utf-8 + replace。
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except AttributeError:      # Python < 3.7
    pass

HERE = os.path.dirname(os.path.abspath(__file__))          # .../ekolang/tools
ROOT = os.path.dirname(HERE)                               # .../ekolang
DEFAULT_EXE = os.path.join(ROOT, "interpreter", "ekoc.exe")
SRC_DIR = os.path.join(ROOT, "interpreter")

# 参与构建的源文件后缀。
#
# `.json` **故意不算**：interpreter/ 下没有 json，Lexer 读的是仓库根的
# keywords.json，而它是**运行期**读的（Lexer::config() 里现读现解析），
# 不参与编译。把它算进来会让「只改了关键字表」误报成「二进制该重编」——
# 而实际上换一张表不需要重编。
SRC_EXTS = (".cpp", ".hpp", ".h")

# 这些目录名不扫。它们当前不存在，但 build/ 哪天被挪进 interpreter/ 就得防一手。
SKIP_DIRS = {"build", "__pycache__", ".git", ".vscode"}


def find_ekoc(explicit=None):
    """测什么就查什么。

    必须和 `run_all_expected.py:38` 同一个取值口径（EKO_BIN 优先），
    否则会出现「门禁说新鲜、测试跑的是另一个二进制」这种更糟的情况：
    门禁成了摆设，还给了虚假的安全感。
    """
    if explicit:
        return explicit
    return os.environ.get("EKO_BIN") or DEFAULT_EXE


def sha256_of(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def disp_rel(path):
    """给「显示用的相对路径」兜底。

    os.path.relpath 遇到**跨盘符**会抛 `ValueError: path is on mount 'D:',
    start on mount 'C:'`。这不是理论问题：换被测二进制是常规操作，
    `$env:EKO_BIN` / `--exe` 指到另一个盘上的构建产物完全正常。

    实测后果（本轮撞到）：不兜底时 `check()` 直接抛异常，被 ci_check.py
    的 except 捕获成 `新鲜度检查抛异常: ValueError(...)`，于是门禁报
    「**无法判定 ekoc 的新鲜度**」的 P0。判据本身是对的（查不了≠通过），
    但**归因是错的**：它说的是「新鲜度查不了」，真实原因是「只是想显示个
    路径却崩了」。把工具故障说成数据不可信，会让人去查错的方向。
    """
    try:
        return os.path.relpath(path, ROOT).replace("\\", "/")
    except ValueError:
        return path


def iter_sources(src_dir):
    """产出 (mtime, relpath)，relpath 相对仓库根（报错时直接可读）。"""
    for dirpath, dirnames, filenames in os.walk(src_dir):
        dirnames[:] = [d for d in dirnames if d not in SKIP_DIRS]
        for fn in filenames:
            if not fn.endswith(SRC_EXTS):
                continue
            full = os.path.join(dirpath, fn)
            try:
                mt = os.path.getmtime(full)
            except OSError:
                continue
            yield mt, disp_rel(full)


def check(exe_path):
    """返回 (status, payload)。status: 'fresh' | 'stale' | 'unknown'"""
    if not os.path.exists(exe_path):
        return "unknown", {"reason": "找不到被测二进制", "exe": exe_path}
    if not os.path.isdir(SRC_DIR):
        return "unknown", {"reason": "找不到源码目录", "src_dir": SRC_DIR}

    exe_mtime = os.path.getmtime(exe_path)
    payload = {
        "exe": disp_rel(exe_path),
        "exe_mtime": exe_mtime,
        "exe_size": os.path.getsize(exe_path),
        "exe_sha256": sha256_of(exe_path),
    }

    newer = []
    newest = None
    total = 0
    for mt, rel in iter_sources(SRC_DIR):
        total += 1
        if newest is None or mt > newest[0]:
            newest = (mt, rel)
        if mt > exe_mtime:
            newer.append((mt, rel))

    payload["source_count"] = total
    payload["newest_source"] = {"mtime": newest[0], "path": newest[1]} if newest else None
    payload["stale_files"] = [{"mtime": m, "path": p} for m, p in
                              sorted(newer, reverse=True)]
    payload["stale_count"] = len(newer)

    if newer:
        payload["reason"] = "exe 比 %d 个源文件旧" % len(newer)
        return "stale", payload
    payload["reason"] = "exe 不比任何源文件旧"
    return "fresh", payload


def fmt_ts(ts):
    return time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(ts))


def report(payload, status):
    out = []
    say = out.append
    say("=" * 74)
    say("构建新鲜度门禁")
    say("=" * 74)
    if "exe_sha256" in payload:
        say("被测二进制  : %s" % payload["exe"])
        say("             %d 字节   mtime %s"
            % (payload["exe_size"], fmt_ts(payload["exe_mtime"])))
        say("             sha256:%s" % payload["exe_sha256"])
    else:
        say("被测二进制  : %s" % payload.get("exe", "?"))
    if "source_count" in payload:
        say("参与构建的源: %d 个（interpreter/**/*.{cpp,hpp,h}）"
            % payload["source_count"])
        ns = payload.get("newest_source")
        if ns:
            say("             最新的一个是 %s  mtime %s"
                % (ns["path"], fmt_ts(ns["mtime"])))
    say("")

    if status == "fresh":
        say("结论: 新鲜。本轮测试结果对当前源码有效。")
    elif status == "stale":
        say("结论: **陈旧** —— 本轮所有测试结果**不证明**任何东西。")
        say("")
        say("比 exe 新的源文件（%d 个）:" % payload["stale_count"])
        for f in payload["stale_files"]:
            say("  %s  %s" % (fmt_ts(f["mtime"]), f["path"]))
        say("")
        say("重编：")
        say("  build.bat")
        say("")
        say("然后重跑测试。**不要**因为「上次是绿的」就跳过重编 ——")
        say("上次那个绿证明的是旧代码。")
    else:
        say("结论: 查不了 —— %s" % payload.get("reason", "?"))
        say("这一项**不算通过**。门禁查不了时不要当成新鲜。")
    say("=" * 74)
    return "\n".join(out)


def main():
    ap = argparse.ArgumentParser(
        description="门禁：被测的 ekoc.exe 是否比 interpreter/ 下的源码新。"
                    "0=新鲜 1=陈旧 2=查不了")
    ap.add_argument("--exe", help="被测二进制（默认取 $EKO_BIN 或 interpreter/ekoc.exe）")
    ap.add_argument("--json", action="store_true", help="输出机器可读结果")
    ap.add_argument("--quiet", action="store_true", help="只在失败时输出文字摘要")
    args = ap.parse_args()

    exe = find_ekoc(args.exe)
    status, payload = check(exe)
    payload["status"] = status

    if args.json:
        print(json.dumps(payload, ensure_ascii=False, indent=2, sort_keys=True))
    elif not (args.quiet and status == "fresh"):
        text = report(payload, status)
        try:
            print(text)
        except Exception:
            sys.stdout.write(text.encode("utf-8", "replace").decode("utf-8", "replace"))
        if status != "fresh":
            print(text, file=sys.stderr)

    return {"fresh": 0, "stale": 1, "unknown": 2}[status]


if __name__ == "__main__":
    sys.exit(main())
