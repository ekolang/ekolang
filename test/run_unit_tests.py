#!/usr/bin/env python3
# run_unit_tests.py
# 运行 gen_unit_tests.py 生成的 10 个单元测试文档，逐用例（每行）精确比对，
# 统计总数/通过/失败，给出 1000 这个结果。同时兼容现有 test_runner（按文档计）。
import os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
# EKO_BIN 可覆盖编译器路径（主 exe 被别人的差分占用时换一个二进制用）
EKO = os.path.abspath(os.environ.get("EKO_BIN")
                      or os.path.join(HERE, "..", "interpreter", "ekoc.exe"))

def strip_cr(s: str) -> str:
    return s.replace("\r", "")

def run_one(eko_path: str):
    r = subprocess.run([EKO, "--no-cache", eko_path],
                       capture_output=True, text=True)
    return r.returncode, strip_cr(r.stdout)

def main():
    if not os.path.exists(EKO):
        print(f"ERROR: 找不到 ekoc: {EKO}")
        sys.exit(2)
    total = passed = failed = 0
    failures = []
    for n in range(1, 11):
        base = f"test_unit{n:02d}_"
        # 找到该编号对应的 .eko（基名含特征）
        cand = [f for f in os.listdir(HERE)
                if f.startswith(f"test_unit{n:02d}_") and f.endswith(".eko")]
        if not cand:
            print(f"[SKIP] 未找到 test_unit{n:02d}_*.eko")
            continue
        eko = os.path.join(HERE, cand[0])
        exp = eko[:-4] + ".expected"
        rc, out = run_one(eko)
        exp_lines = strip_cr(open(exp, encoding="utf-8").read()).split("\n")
        # 去掉末尾空行
        while exp_lines and exp_lines[-1] == "":
            exp_lines.pop()
        out_lines = out.split("\n")
        while out_lines and out_lines[-1] == "":
            out_lines.pop()
        doc_total = len(exp_lines)
        doc_pass = 0
        for idx, el in enumerate(exp_lines):
            al = out_lines[idx] if idx < len(out_lines) else "<MISSING>"
            ok = (al == el)
            total += 1
            if ok:
                passed += 1; doc_pass += 1
            else:
                failed += 1
                failures.append(f"{os.path.basename(eko)}#{idx+1}: expected[{el}] actual[{al}]")
        status = "PASS" if doc_pass == doc_total and rc == 0 else "FAIL"
        print(f"[{status}] {os.path.basename(eko)}  ({doc_pass}/{doc_total} cases)")
    print(f"\n==== 1000-unit summary: {total} total / {passed} passed / {failed} failed ====")
    if failures:
        print("\n--- failures ---")
        for f in failures[:200]:
            print(f)
    sys.exit(0 if failed == 0 else 1)

if __name__ == "__main__":
    main()
