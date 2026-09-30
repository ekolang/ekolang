#!/usr/bin/env python3
"""Run every test/*.eko that has a .expected sibling, compare exact stdout."""
import os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))
EKO = os.path.join(ROOT, "interpreter", "ekoc.exe")

def norm(s):
    return s.replace("\r\n", "\n").replace("\r", "\n")

# 源文件里带这个标记的用例按「内容集合」比，不校验行序。
# `go` 起的协程是真并发，打印顺序天生不确定（test_goroutine.eko 连跑 5 次
# 能拿到 5 种排列）。要求逐行一致等于要求「并发 = 确定性」，那是假的。
# 少了任何一行、或多出一行，排序后仍然会被抓出来。
# 标记是注释，不影响语义。
UNORDERED_MARKERS = ("diff: unordered", "输出顺序无关")


def is_unordered(eko_path):
    try:
        src = open(eko_path, encoding="utf-8", errors="replace").read()
    except OSError:
        return False
    return any(m in src for m in UNORDERED_MARKERS)


def main():
    if not os.path.exists(EKO):
        print("ERROR: ekoc.exe not found"); sys.exit(2)
    names = sorted(f for f in os.listdir(HERE)
                   if f.endswith(".eko") and os.path.exists(os.path.join(HERE, f[:-4] + ".expected")))
    passed, failed = [], []
    for n in names:
        path = os.path.join(HERE, n)
        exp = norm(open(os.path.join(HERE, n[:-4] + ".expected"), encoding="utf-8", errors="replace").read())
        try:
            r = subprocess.run([EKO, "--no-cache", path],
                               capture_output=True, text=True, encoding="utf-8",
                               errors="replace", timeout=8)
        except subprocess.TimeoutExpired:
            failed.append((n, "TIMEOUT", exp, "<hung>", ""))
            continue
        got = norm(r.stdout)
        if is_unordered(path):
            exp_cmp = "\n".join(sorted(exp.split("\n")))
            got_cmp = "\n".join(sorted(got.split("\n")))
        else:
            exp_cmp, got_cmp = exp, got
        if got_cmp == exp_cmp and r.returncode == 0:
            passed.append(n)
        else:
            failed.append((n, r.returncode, exp_cmp, got_cmp, r.stderr))
    for n, rc, exp, got, err in failed:
        print(f"[FAIL] {n}  (exit={rc})")
        if rc == "TIMEOUT":
            print("    program hung (no exit within 8s)")
            continue
        e, g = exp.splitlines(), got.splitlines()
        for i in range(max(len(e), len(g))):
            a = e[i] if i < len(e) else "<missing>"
            b = g[i] if i < len(g) else "<missing>"
            if a != b:
                print(f"    line {i+1}: expected={a!r}  got={b!r}")
        if err.strip():
            print(f"    stderr: {err.strip()[:200]}")
    print(f"\n==== {len(passed)+len(failed)} cases: {len(passed)} passed / {len(failed)} failed ====")
    return 1 if failed else 0

sys.exit(main())
