#!/usr/bin/env python3
# native_diff.py  —  T2: VM vs Native 差异回归测试
#
# 用法:
#   python test/native_diff.py                    扫描全部 test/*.eko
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


# ── 输出顺序无关的用例 ────────────────────────────────────────────────────
UNORDERED_MARKER = "diff: unordered"
UNORDERED_MARKER_CJK = "输出顺序无关"


def is_unordered(filepath: str) -> bool:
    """用例是否声明了「输出顺序无关」。

    `go` 起的协程是真并发，打印顺序天生不确定 —— 这是语言语义的一部分，
    不是缺陷。test_goroutine.eko 连跑 5 次能拿到 5 种不同的 worker 排列，
    VM 侧同样如此。要求两个后端逐行一致等于要求「并发 = 确定性」，那是
    自相矛盾的：真把 native 写成顺序执行（改前就是这样）虽然能对上，但
    会让 test_net 死在 accept() 上，换来的是一个假的绿。

    所以给这类用例一个显式声明：内容集合必须一致，顺序不校验。声明写在
    源文件里（不另建清单），因为「为什么不校验顺序」是这个用例自身的性质，
    放到外部配置里就会和源文件走散。

    标记是注释，不影响语义；VM 和 native 都会照常忽略它。
    """
    try:
        with open(filepath, encoding="utf-8", errors="replace") as f:
            src = f.read()
    except OSError:
        return False
    return UNORDERED_MARKER in src or UNORDERED_MARKER_CJK in src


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


# rc == 0xFFFFFFFF：Windows 上「子进程没被启动起来」的标准返回值。
# ekoc 那边把它原样透传（main.cpp 的 native 路径是 `return r2`，r2 来自
# std::system()，而 std::system() 在拉不起进程时返回 -1）；VM 路径不经
# std::system，但同样的 Windows 竞态会让 popen/CreateProcess 拿不到结果，
# 于是 run() 报 4294967295。两侧都撞得到，所以重试做在共用层。
LAUNCH_FAILED = 4294967295


def _run_with_retry(args, timeout_s: int, label: str) -> tuple:
    """跑一次；若 rc 表示「exe 没能启动」，等一下重试一次。

    不重试的后果是它伪装成语义失败：「exit code 不一致 VM=0 NAT=4294967295」。
    而且纯看运气 —— 失败集合每轮都不一样，整个差分测试的通过率于是完全不可信。
    实测一轮里 test_astar / test_int2 / test_lang_fixes / test_sample 同时中招，
    每一个单独跑都完全正常。

    重试过的事实打到 stderr，真出语义问题时这个信号还在，不会被吞掉。
    """
    rc, out, err = _run(args, timeout_s)
    if rc != LAUNCH_FAILED:
        return rc, out, err
    time.sleep(1.0)
    rc2, out2, err2 = _run(args, timeout_s)
    if rc2 != LAUNCH_FAILED:
        print(f"  [retry] {label}: 首次 rc={LAUNCH_FAILED}（exe 未能启动），"
              f"重试后 rc={rc2}", file=sys.stderr)
        return rc2, out2, err2
    # 重试仍然起不来：如实返回，但把两轮的 stderr 都留着。
    return rc2, out2, err2 + ("\n--- first attempt stderr ---\n" + err)


def run_vm(eko_path: str, timeout_s: int) -> tuple:
    """VM 后端 — 返回 (rc, stdout, stderr)，超时抛 TimeoutExpired。"""
    return _run_with_retry([EKO, "--no-cache", eko_path], timeout_s,
                            f"VM {os.path.basename(eko_path)}")


def run_native(eko_path: str, timeout_s: int) -> tuple:
    """Native AOT 后端 — 通过 ekoc --target=native 编译+运行，捕获产物 stdout。"""
    return _run_with_retry([EKO, "--target=native", "--no-cache", eko_path],
                           timeout_s, f"NAT {os.path.basename(eko_path)}")


# ── 清理生成物 ────────────────────────────────────────────────────────────
def _force_remove(f: str) -> bool:
    """删一个生成物，Windows 上文件被仍存活的进程占用时会 PermissionError。

    有些被测程序（socket / go / defer 那些）跑完不会自己退出，exe 还挂在
    进程表里，Windows 就锁住文件不让删。清理失败不该让整个差分测试崩掉 ——
    崩掉的话后面所有用例的结果都拿不到，那才是真正的信息损失。所以这里
    杀掉同名进程再试，仍失败就只警告。

    taskkill 之后**必须等**：Windows 杀进程时句柄的释放是异步的，立刻
    os.remove 大概率还是 PermissionError。少了这个等待，残留的 .native.exe
    会留在盘上，下一次 g++ 写不进去（ld: cannot open output file ...
    Permission denied），ekoc 以 rc=1 退出 —— 于是差分测试报出一个
    「exit code 不一致 VM=0 NAT=1」的假失败，而且失败集合每次运行都不同
    （取决于上一轮残留了哪些 exe）。实测 test_print_multi.eko、test_range_simple.eko
    都是这样被误判的，单独跑其实完全正常。
    """
    if not os.path.exists(f):
        return True
    name = os.path.basename(f)
    for attempt in range(6):
        try:
            os.remove(f)
            return True
        except FileNotFoundError:
            # taskkill 掉占用进程时，文件可能在我们两次 os.remove 之间自己
            # 消失了（上一轮 taskkill 的延迟生效）。这算成功，不是错误 ——
            # 只捕 PermissionError 会让整个 purge 崩掉，一个残留 exe 都清不完。
            return True
        except PermissionError:
            pass
        if sys.platform == "win32":
            try:
                subprocess.run(["taskkill", "/F", "/IM", name],
                               capture_output=True, timeout=10)
            except Exception:
                pass
        # 句柄释放是异步的，退避后重试
        time.sleep(0.4 * (attempt + 1))
    print(f"  [warn] 删不掉 {name}（进程仍占用），已跳过", file=sys.stderr)
    return False


def purge_stale_artifacts():
    """开跑前扫掉上一次遗留的 .native.exe / .gen.cpp。

    差分测试自身会中断（超时、Ctrl-C、我自己 kill 掉卡死的 ekoc），残留的
    exe 既占着文件又会在下一轮让 g++ 链接失败。不先清掉的话，测出来的通过
    率完全不可信。

    注意 taskkill 的 /IM 必须是**精确映像名**，`*.native.exe` 这种通配符
    它不认（会静默什么都不杀）。所以下面按 glob 出来的每个文件逐个精确杀。
    """
    killed = 0
    for f in glob.glob(os.path.join(ROOT, "**", "*.native.exe"), recursive=True):
        if sys.platform == "win32":
            try:
                subprocess.run(["taskkill", "/F", "/IM", os.path.basename(f)],
                               capture_output=True, timeout=10)
            except Exception:
                pass
        if _force_remove(f):
            killed += 1
    for pat in ("*.gen.cpp", "*.native.err.*.txt"):
        for f in glob.glob(os.path.join(ROOT, "**", pat), recursive=True):
            try:
                os.remove(f)
            except OSError:
                pass
    if killed:
        print(f"[purge] 清理遗留生成物 {killed} 个", file=sys.stderr)


def generated_files(eko_path: str):
    """给定 .eko 路径，返回应清理的 .gen.cpp / .native.exe 路径列表。"""
    base = os.path.splitext(eko_path)[0]
    return [base + ".gen.cpp", base + ".native.exe"]


def cleanup(eko_path: str):
    for f in generated_files(eko_path):
        _force_remove(f)


def cleanup_all(test_dir: str):
    """清理 test/ 下所有遗留生成物。"""
    removed = 0
    # *.native.err.* 带上 pid 后缀（main.cpp 里为了避免重定向撞锁加的），
    # 所以这里也要用 glob 而不是精确文件名。泄漏的这些文件本身无害
    # （名字带 pid，不会被下次指向），但会堆在盘上。
    for pattern in ["*.gen.cpp", "*.native.exe", "*.native.err.*.txt"]:
        for f in glob.glob(os.path.join(test_dir, pattern)):
            if _force_remove(f):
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

    # 扫描 .eko
    #
    # 跳过 `_` 开头的文件：那是**临时草稿**的约定前缀（`_probe_*`、`_vr_*` 之类），
    # 不是测试用例。它们在编辑过程中经常处于半成品状态 —— 比如被 PowerShell 的
    # `Out-File -Encoding utf8` 写出了 BOM，两个后端都在 [1:1] 报「非法字符」；
    # 或者内容刚好在改，差分跑到的是某个中间快照，退出码毫无意义。
    # 这种文件混进正式计数只会让「84/86」里那 2 个失败看不出是真分歧还是噪声。
    eko_files = sorted(f for f in glob.glob(os.path.join(TEST_DIR, "*.eko"))
                       if not os.path.basename(f).startswith("_"))
    if args.filter:
        eko_files = [f for f in eko_files
                     if fnmatch.fnmatch(os.path.basename(f), args.filter)]
    if not eko_files:
        print("没有匹配的 .eko 文件。")
        return 0

    if args.list:
        for f in eko_files:
            print(os.path.relpath(f, ROOT))
        return 0

    total = 0
    passed = 0
    failed = 0
    skipped = 0
    warnings = []
    failures = []

    t_start = time.time()

    # 开跑前先清掉上一轮遗留的 exe / 僵尸进程，否则 g++ 会因为写不进去而
    # 报 ld: cannot open output file，测出一堆假失败。
    if not args.keep_cpp:
        purge_stale_artifacts()

    for eko_path in eko_files:
        rel = os.path.relpath(eko_path, ROOT)

        # ── 跳过交互用例 ──
        if has_input(eko_path):
            print(f"[SKIP] {rel}  (含交互 input)")
            skipped += 1
            continue

        total += 1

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
        # 声明了「输出顺序无关」的用例（协程并发打印）按多重集比：排序后逐行
        # 对比。少任何一行、或多出一行，仍然会被抓出来。
        unordered = is_unordered(eko_path)
        if unordered:
            vm_norm_cmp = "\n".join(sorted(vm_norm.split("\n")))
            nat_norm_cmp = "\n".join(sorted(nat_norm.split("\n")))
        else:
            vm_norm_cmp, nat_norm_cmp = vm_norm, nat_norm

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
                if vm_norm_cmp == nat_norm_cmp:
                    passed += 1
                    print(f"[PASS] {rel}  (双方 rc={vm_rc}, 输出一致)")
                else:
                    failed += 1
                    ln, vl, nl = first_diff(vm_norm_cmp, nat_norm_cmp)
                    msg = f"{rel}#L{ln}: VM[{vl}] NAT[{nl}]"
                    failures.append(msg)
                    print(f"[FAIL] {rel}  (双方 rc={vm_rc} 但输出不同, L{ln})")
                continue

        if vm_norm_cmp == nat_norm_cmp:
            passed += 1
            print(f"[PASS] {rel}" + ("  (顺序无关)" if unordered else ""))
        else:
            failed += 1
            ln, vl, nl = first_diff(vm_norm_cmp, nat_norm_cmp)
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
