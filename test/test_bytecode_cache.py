#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
字节码缓存往返回归测试（B0.1）。

为什么这个测试必须是独立的 .py，而不是 test/*.eko + .expected：

    test/run_all_expected.py:98 硬编码了 `args += ["--no-cache", path]`。
    也就是说整套 golden 测试**从结构上就绕开了字节码缓存**——
    它一次都不会创建 .bc 文件，也就一次都走不到被修的那段代码。

    后果有两个，都实测过：
      1. 修之前，run_all_expected.py 跑 1 次、3 次、74 次都是 74/74，
         因为它根本没执行到出错的代码路径。
      2. 所以「74/74 通过」不能作为本修复的验收依据，必须另有测试。

    套件的发现规则是「*.eko 且有同名 .expected 的兄弟文件」，
    因此 .py 文件对它不可见（与 test/agent-chanmin/ 同一套规避逻辑）。

判定依据（不依赖任何黄金文件）：
    同一份源码，「绕过缓存运行」与「命中缓存运行」的输出必须逐字节相同。
    缓存是纯粹的加速手段，它不允许改变程序语义。

用法：
    python test/test_bytecode_cache.py
    EKO_BIN=<path/to/ekoc.exe> python test/test_bytecode_cache.py
"""

import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EKO = os.environ.get("EKO_BIN") or os.path.join(ROOT, "interpreter", "ekoc.exe")

# ── 探针源码 ────────────────────────────────────────────────────────────────
# 每一条都对应一个实测确认过的截断点。

P_INT = """// int64 常量：缓存往返不得改变任何一个值
print(4294967296)          // 2^32，原先在此开始损坏
print(5000000000)
print(9223372036854775807) // INT64_MAX
print(-4294967296)
print(-5000000000)
"""

P_STR = """// 字符串常量：长度字段原先是 uint8_t，>=256 字节被截成 mod 256
s := "%s"
print(len(s))
print(s[%d])
"""

P_FLOAT = """// 浮点：原先已按两个 u32 存，理论上无损——这里作为对照，确认没被改坏
print(1.7976931348623157e+308)
print(5e-324)
print(3.141592653589793)
print(-1.7976931348623157e+308)
"""


class Failure(Exception):
    pass


def clean_caches(d):
    for n in os.listdir(d):
        if n.startswith(".lgg_cache_"):
            os.remove(os.path.join(d, n))


def run(prog, no_cache=False, extra=(), cwd=None):
    args = [EKO]
    if no_cache:
        args.append("--no-cache")
    args += list(extra)
    args.append(prog)
    p = subprocess.run(args, capture_output=True, timeout=180, cwd=cwd)
    return p.returncode, p.stdout.decode("utf-8", "replace")


def roundtrip(d, name, source, expect_lines=None):
    """写探针 -> 跑 3 次 -> 断言 run1 == run3，并校验期望值。"""
    path = os.path.join(d, name + ".eko")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(source)
    clean_caches(d)

    # cwd=d 是必须的：实测缓存文件写在**当前工作目录**，不是源文件旁边。
    # 不指定就会把 .lgg_cache_*.bc 扔到仓库根目录去污染别人的 git status。
    rc1, o1 = run(path, no_cache=True, cwd=d)     # 绕过缓存
    rc2, o2 = run(path, cwd=d)                    # 首次带缓存：写缓存
    rc3, o3 = run(path, cwd=d)                    # 读缓存
    rc4, o4 = run(path, cwd=d)                    # 再读一次

    if rc1 != 0:
        raise Failure("%s: --no-cache 运行就失败了 rc=%d\n%s" % (name, rc1, o1))
    if o1 != o3:
        diff = [(a, b) for a, b in zip(o1.splitlines(), o3.splitlines()) if a != b]
        raise Failure("%s: 命中缓存后输出变了\n  无缓存: %r\n  读缓存: %r\n  差异: %r"
                      % (name, o1, o3, diff))
    if o1 != o4:
        raise Failure("%s: 第 3 次与第 4 次运行不一致（缓存不稳定）" % name)
    if expect_lines is not None:
        got = o1.splitlines()
        if got != expect_lines:
            raise Failure("%s: 值不对\n  期望: %r\n  实得: %r" % (name, expect_lines, got))
    return o1


def test_old_cache_rejected(d):
    """旧格式（VERSION 4）缓存必须被拒绝，而不是误读。"""
    path = os.path.join(d, "oldver.eko")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("print(5000000000)\n")
    clean_caches(d)
    run(path, cwd=d)
    run(path, cwd=d)

    caches = [n for n in os.listdir(d) if n.startswith(".lgg_cache_")]
    if not caches:
        raise Failure("oldver: 没能生成缓存文件，测试无意义")
    cpath = os.path.join(d, caches[0])
    data = bytearray(open(cpath, "rb").read())
    if data[4] < 5:
        raise Failure("oldver: 当前二进制写出的缓存 VERSION=%d，期望 >=5。"
                      "解释器可能不是修好的那一份" % data[4])
    # 把版本号改回 4，模拟「改动之前生成的旧缓存」
    data[4] = 4
    with open(cpath, "wb") as f:
        f.write(bytes(data))

    rc, out, = run(path, extra=("--debug",), cwd=d)
    if "Bytecode cache hit" in out:
        raise Failure("oldver: 旧格式缓存被命中了——版本闸门没生效")
    if "5000000000" not in out:
        raise Failure("oldver: 旧缓存被拒绝后没有得到正确值，实际输出 %r" % out)
    return "VERSION 4 缓存被拒绝并重编译，输出正确"


def main():
    if not os.path.exists(EKO):
        print("ERROR: 找不到 ekoc 可执行文件: %s" % EKO)
        print("       可用 EKO_BIN 环境变量指定。")
        return 2

    d = tempfile.mkdtemp(prefix="eko_bc_cache_")
    results = []
    try:
        results.append(("int64 边界值", roundtrip(
            d, "p_int", P_INT,
            expect_lines=["4294967296", "5000000000", "9223372036854775807",
                          "-4294967296", "-5000000000"])))

        # 283 字节的字符串：原先读回来只剩 27（283 mod 256）
        results.append(("283 字节字符串", roundtrip(
            d, "p_str", P_STR % ("A" * 283, 282),
            expect_lines=["283", "A"])))

        # 320 字节：原先变成 64，且 s[299] 越界取到 nil
        results.append(("320 字节字符串 + 越界下标", roundtrip(
            d, "p_str2", P_STR % ("B" * 320, 319),
            expect_lines=["320", "B"])))

        # UTF-8 多字节：原先长度字段按字节截断，会从字符中间切开。
        # 实测语义：len() 返回**字节数**（200 个中文字符 = 600 字节）；
        # 下标落在字符中间的字节上时返回 nil（s[2] 确实是 nil，不是 bug），
        # 所以这里只取字符起始位置做断言。
        results.append(("多字节 UTF-8 字符串", roundtrip(
            d, "p_utf8", P_STR % ("中" * 200, 0),
            expect_lines=["600", "中"])))

        results.append(("浮点极值（对照项）", roundtrip(
            d, "p_float", P_FLOAT)))

        results.append(("旧格式缓存被拒绝", test_old_cache_rejected(d)))
    except Failure as e:
        print("FAIL: %s" % e)
        return 1
    finally:
        shutil.rmtree(d, ignore_errors=True)

    for name, _ in results:
        print("  PASS  %s" % name)
    print("\n字节码缓存往返测试: %d/%d 通过" % (len(results), len(results)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
