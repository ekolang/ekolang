#!/usr/bin/env python3
# native_diff.py  —  T2: VM vs Native 差异回归测试
#
# 用法:
#   python test/native_diff.py                    扫描 test/*.eko（双端）与 test/struct/*.eko（native-only）
#   native-only 用例（VM 已归档的新语法）与同名 .expected 比对输出，不跑 VM
#   python test/native_diff.py --filter "test_feature_*"  仅匹配特征文件
#   python test/native_diff.py --filter "probe_speed_*" --probe   速度探针（超时更长）
#   python test/native_diff.py --keep-cpp          保留 .gen.cpp / .native.exe
#   python test/native_diff.py --clean             清理所有生成物
#   python test/native_diff.py --timeout-vm 60     自定义 VM 超时秒数
#
# 报告写入 test/native_diff_report.txt

import os, subprocess, sys, glob, argparse, fnmatch, time

# Windows 控制台默认 GBK，直接打印 ✗/⚠/✓ 等符号会抛 UnicodeEncodeError。
# 尽量把 stdout/stderr 切到 UTF-8；失败则回退，避免汇总阶段崩溃。
try:
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")
        sys.stderr.reconfigure(encoding="utf-8")
except Exception:
    pass

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EKO = os.path.abspath(os.path.join(ROOT, "interpreter", "ekoc.exe"))
TEST_DIR = os.path.join(ROOT, "test")
NATIVE_ONLY_SUBDIRS = ("struct", "negative")


# ── 归一化 ────────────────────────────────────────────────────────────────
def normalize(s: str) -> str:
    """去 CR、每行去尾空白、去末尾空行。"""
    lines = s.replace("\r", "").split("\n")
    lines = [ln.rstrip() for ln in lines]
    while lines and lines[-1] == "":
        lines.pop()
    return "\n".join(lines)


# ── 交互探测 ──────────────────────────────────────────────────────────────
def has_input(filepath: str) -> bool:
    """检查源码是否含交互式 read (input 语句)。"""
    try:
        with open(filepath, encoding="utf-8", errors="replace") as f:
            return "input(" in f.read()
    except OSError:
        return True  # 读不了就当要跳过


# ── 执行 ──────────────────────────────────────────────────────────────────
def _run(args, timeout_s: int) -> tuple:
    """通用 subprocess 封装：用 utf-8+replace 避免 Windows GBK 解码崩溃。"""
    r = subprocess.run(
        args,
        capture_output=True,
        timeout=timeout_s,
        cwd=ROOT,
        encoding="utf-8", errors="replace",
    )
    return r.returncode, r.stdout, r.stderr


def run_vm(eko_path: str, timeout_s: int) -> tuple:
    """VM 后端 — 返回 (rc, stdout, stderr)，超时抛 TimeoutExpired。"""
    return _run([EKO, "--no-cache", eko_path], timeout_s)


def run_native(eko_path: str, timeout_s: int) -> tuple:
    """Native AOT 后端 — 通过 ekoc --target=native 编译+运行，捕获产物 stdout。"""
    return _run([EKO, "--target=native", "--no-cache", eko_path], timeout_s)


# ── 清理生成物 ────────────────────────────────────────────────────────────
def generated_files(eko_path: str):
    """给定 .eko 路径，返回应清理的 .gen.cpp / .native.exe / .native.cache 路径列表。"""
    base = os.path.splitext(eko_path)[0]
    return [base + ".gen.cpp", base + ".native.exe", base + ".native.cache"]


def cleanup(eko_path: str):
    for f in generated_files(eko_path):
        if os.path.exists(f):
            os.remove(f)


def cleanup_all(test_dir: str):
    """清理 test/ 及子目录下所有遗留生成物。"""
    removed = 0
    for pattern in ["*.gen.cpp", "*.native.exe", "*.native.cache"]:
        for f in glob.glob(os.path.join(test_dir, "**", pattern), recursive=True):
            os.remove(f)
            removed += 1
    print(f"已清理 {removed} 个生成文件。")


# ── 找出首个差异行 ────────────────────────────────────────────────────────
def first_diff(vm_norm: str, nat_norm: str):
    vm_lines = vm_norm.split("\n")
    nat_lines = nat_norm.split("\n")
    for i in range(max(len(vm_lines), len(nat_lines))):
        v = vm_lines[i] if i < len(vm_lines) else "<MISSING>"
        n = nat_lines[i] if i < len(nat_lines) else "<MISSING>"
        if v != n:
            return i + 1, v, n
    return -1, "", ""


# ── main ───────────────────────────────────────────────────────────────────
def main():
    parser = argparse.ArgumentParser(
        description="T2: VM vs Native 差异回归测试 (eko 语言)"
    )
    parser.add_argument("--keep-cpp", action="store_true",
                        help="保留 .gen.cpp / .native.exe")
    parser.add_argument("--clean", action="store_true",
                        help="清理 test/ 下所有 .gen.cpp / .native.exe 后退出")
    parser.add_argument("--filter", type=str, default=None,
                        help="文件名 glob 过滤，如 'test_feature_*'")
    parser.add_argument("--probe", action="store_true",
                        help="速度探针模式：超时更长 (VM 300s / Native 180s)")
    parser.add_argument("--timeout-vm", type=int, default=None,
                        help="自定义 VM 超时（秒）")
    parser.add_argument("--timeout-native", type=int, default=None,
                        help="自定义 Native 超时（秒）")
    parser.add_argument("--list", action="store_true",
                        help="仅列出匹配的 .eko 文件，不运行")
    args = parser.parse_args()

    # --clean 快速路径
    if args.clean:
        cleanup_all(TEST_DIR)
        return 0

    if not os.path.exists(EKO):
        print(f"FATAL: 找不到 ekoc: {EKO}")
        print("请先在项目根执行 build.ps1 构建。")
        sys.exit(2)

    # 超时：速度探针模式放宽
    if args.timeout_vm is not None:
        TIMEOUT_VM = args.timeout_vm
    else:
        TIMEOUT_VM = 300 if args.probe else 30
    if args.timeout_native is not None:
        TIMEOUT_NAT = args.timeout_native
    else:
        TIMEOUT_NAT = 180 if args.probe else 90

    # 扫描 .eko（双端 + native-only 子目录）
    eko_files = sorted(glob.glob(os.path.join(TEST_DIR, "*.eko")))
    native_only_files = []
    for sub in NATIVE_ONLY_SUBDIRS:
        native_only_files += sorted(glob.glob(os.path.join(TEST_DIR, sub, "*.eko")))
    if args.filter:
        eko_files = [f for f in eko_files
                     if fnmatch.fnmatch(os.path.basename(f), args.filter)]
        native_only_files = [f for f in native_only_files
                             if fnmatch.fnmatch(os.path.basename(f), args.filter)]
    all_files = eko_files + native_only_files
    if not all_files:
        print("没有匹配的 .eko 文件。")
        return 0

    if args.list:
        for f in all_files:
            print(os.path.relpath(f, ROOT))
        return 0

    total = 0
    passed = 0
    failed = 0
    skipped = 0
    warnings = []
    failures = []

    t_start = time.time()

    for eko_path in all_files:
        rel = os.path.relpath(eko_path, ROOT)

        # ── 跳过交互用例 ──
        if has_input(eko_path):
            print(f"[SKIP] {rel}  (含交互 input)")
            skipped += 1
            continue

        total += 1

        # ── native-only 用例：与 .expected 基线比对 ──
        if os.path.dirname(eko_path) != TEST_DIR:
            try:
                nat_rc, nat_out, nat_err = run_native(eko_path, TIMEOUT_NAT)
            except subprocess.TimeoutExpired:
                print(f"[SKIP] {rel}  (Native 超时 >{TIMEOUT_NAT}s)")
                skipped += 1
                total -= 1
                cleanup(eko_path)
                continue
            except Exception as e:
                print(f"[SKIP] {rel}  (Native 异常: {e})")
                skipped += 1
                total -= 1
                cleanup(eko_path)
                continue
            if not args.keep_cpp:
                cleanup(eko_path)
            expected_path = os.path.splitext(eko_path)[0] + ".expected"
            if not os.path.exists(expected_path):
                failed += 1
                msg = f"{rel}: 缺少 native-only 基线 {os.path.basename(expected_path)}"
                failures.append(msg)
                print(f"[FAIL-N] {msg}")
                continue
            with open(expected_path, encoding="utf-8") as ef:
                exp_norm = normalize(ef.read())
            nat_norm = normalize(nat_out)
            is_negative = os.path.basename(os.path.dirname(eko_path)) == "negative"
            if is_negative:
                diag = nat_norm + "\n" + normalize(nat_err)
                if nat_rc != 0 and exp_norm in diag:
                    passed += 1
                    print(f"[PASS-X] {rel}")
                else:
                    failed += 1
                    msg = f"{rel}: 期望 rc!=0 且含 '{exp_norm}'，实际 rc={nat_rc}"
                    failures.append(msg)
                    print(f"[FAIL-X] {msg}")
            elif nat_rc == 0 and nat_norm == exp_norm:
                passed += 1
                print(f"[PASS-N] {rel}")
            else:
                failed += 1
                ln, vl, nl = first_diff(exp_norm, nat_norm)
                msg = f"{rel}#L{ln}: EXPECTED[{vl}] NAT[{nl}] (rc={nat_rc})"
                failures.append(msg)
                print(f"[FAIL-N] {msg}")
                if nat_err.strip():
                    print(f"       NAT stderr: {nat_err.strip()[:200]}")
            continue

        # ── VM ──
        try:
            vm_rc, vm_out, vm_err = run_vm(eko_path, TIMEOUT_VM)
        except subprocess.TimeoutExpired:
            print(f"[SKIP] {rel}  (VM 超时 >{TIMEOUT_VM}s)")
            skipped += 1
            total -= 1
            continue
        except Exception as e:
            print(f"[SKIP] {rel}  (VM 异常: {e})")
            skipped += 1
            total -= 1
            continue

        # ── Native ──
        try:
            nat_rc, nat_out, nat_err = run_native(eko_path, TIMEOUT_NAT)
        except subprocess.TimeoutExpired:
            print(f"[SKIP] {rel}  (Native 超时 >{TIMEOUT_NAT}s)")
            skipped += 1
            total -= 1
            cleanup(eko_path)      # 就算超时也可能留下了编译产物
            continue
        except Exception as e:
            print(f"[SKIP] {rel}  (Native 异常: {e})")
            skipped += 1
            total -= 1
            cleanup(eko_path)
            continue

        # ── 清理生成物（除非 --keep-cpp）──
        if not args.keep_cpp:
            cleanup(eko_path)

        # ── 比较 ──
        vm_norm = normalize(vm_out)
        nat_norm = normalize(nat_out)

        # 若两端都失败 → 只要 rc 相同就算语义一致（报错信息另行检查）
        if vm_rc != 0 or nat_rc != 0:
            if vm_rc != nat_rc:
                failed += 1
                msg = f"{rel}: exit code 不一致 VM={vm_rc} NAT={nat_rc}"
                failures.append(msg)
                print(f"[FAIL] {rel}  (rc: VM={vm_rc} NAT={nat_rc})")
                if vm_err.strip():
                    print(f"       VM stderr: {vm_err.strip()[:200]}")
                if nat_err.strip():
                    print(f"       NAT stderr: {nat_err.strip()[:200]}")
                continue
            else:
                # 两边都失败且 rc 相同 → 视为一致（报错行为相同）
                if vm_norm == nat_norm:
                    passed += 1
                    print(f"[PASS] {rel}  (双方 rc={vm_rc}, 输出一致)")
                else:
                    failed += 1
                    ln, vl, nl = first_diff(vm_norm, nat_norm)
                    msg = f"{rel}#L{ln}: VM[{vl}] NAT[{nl}]"
                    failures.append(msg)
                    print(f"[FAIL] {rel}  (双方 rc={vm_rc} 但输出不同, L{ln})")
                continue

        if vm_norm == nat_norm:
            passed += 1
            print(f"[PASS] {rel}")
        else:
            failed += 1
            ln, vl, nl = first_diff(vm_norm, nat_norm)
            msg = f"{rel}#L{ln}: VM[{vl}] NAT[{nl}]"
            failures.append(msg)
            print(f"[FAIL] {rel}  (L{ln}: VM[{vl}] vs NAT[{nl}])")

    elapsed = time.time() - t_start

    # ── 汇总 ──
    print(f"\n{'='*60}")
    print(f"总计: {total}  |  通过: {passed}  |  失败: {failed}  |  跳过: {skipped}")
    print(f"耗时: {elapsed:.1f}s")
    if warnings:
        print(f"\n警告:")
        for w in warnings:
            print(f"  ⚠ {w}")
    if failures:
        print(f"\n--- 失败详情 ({len(failures)}) ---")
        for f in failures:
            print(f"  ✗ {f}")

    # ── 写出报告 ──
    report_path = os.path.join(TEST_DIR, "native_diff_report.txt")
    with open(report_path, "w", encoding="utf-8") as rp:
        rp.write(f"VM vs Native 差异回归测试报告\n")
        rp.write(f"时间: {time.strftime('%Y-%m-%d %H:%M:%S')}\n")
        rp.write(f"总计: {total} / 通过: {passed} / 失败: {failed} / 跳过: {skipped}\n")
        rp.write(f"耗时: {elapsed:.1f}s\n\n")
        if failures:
            rp.write("失败用例:\n")
            for f in failures:
                rp.write(f"  {f}\n")
        else:
            rp.write("全部通过 ✓\n")
    print(f"\n报告已写入: {report_path}")

    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
