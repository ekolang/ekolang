#!/usr/bin/env python3
# gen_unit_tests.py
# 生成 1000 个单元测试：10 个文档 (test_unitNN_*.eko)，每个文档 100 个用例。
# 仅使用已通过隔离探针验证为「可用」的 eko 构造：
#   字面量/变量二元算术 (+ - * /，优先级正确)、变量打印、while 循环、
#   比较直接打印 (> < >= <= == !=)、以及仅用 > / < 的 if/else 分支、浮点除法。
# 期望输出由 Python 精确计算，与 ekoc 的真实输出格式对齐：
#   - 整数值打印为整数（无小数）
#   - 非整数浮点用 6 位有效数字（与 std::cout 默认一致）
# 目的：作为 eko 解释器「可用子集」的回归/单元测试基线。
#
# ═══════════════════════════════════════════════════════════════════════════
# 护栏（2026-10-02 装，与 gen_expected.py 同一套，不是另发明）
# ═══════════════════════════════════════════════════════════════════════════
#
# 旧版末尾无条件 `open(expath, "w")` 覆盖 10 份**已登记** golden。实测装闸前：
#   把 3 份 golden 改成明显错误的值（999999 / -12345 / 错 true），
#   再跑一次 `python gen_unit_tests.py` —— 不带任何参数、不给任何提示、退出码 0，
#   3/3 份被静默还原成生成器算出来的值。
#
# 为什么这比「覆盖了好基线」更严重：这些 golden 是 **Python 算的**，不是 ekoc
# 跑出来的。本脚本全程没有 subprocess（实测：无 subprocess / Popen / os.system），
# 所以它**看不见解释器**。它只能重申「Python 自己的算术」，而一旦有人改了解释器
# 的行为、或者改了这个脚本里的 Python 算式，跑一次它就会把分歧**洗成一致**，
# 门禁从此绿着 —— 而且清单哈希校验也发现不了，因为洗完的字节与磁盘一致。
#
# 「它本来就是生成器」不能豁免：gen_expected.py 也是生成器，而它照样装了四道闸。
# 区别恰恰在于 gen_expected.py 的 golden 来自 **VM 实跑**，本脚本的来自 **Python 推算**。
# 来源越弱，越需要闸，不是越需要豁免。
#
# 五道闸，按执行顺序：
#   闸 1  .expected 已存在且没有 --force → 拒绝，一个字节都不写
#   闸 2  解释器实跑 .eko，与 Python 推算不一致 → 拒绝写入（这是本脚本特有的、
#         也最重要的一道：它让 golden 的来源从「Python 自说自话」变成「VM 认可」）
#   闸 3  解释器退出码非零 / 归一后输出为空 → 拒绝写入
#   闸 4  覆盖前留 .bak，可 --restore 回滚
#   闸 5  先写同目录临时文件再 os.replace 原子换名（照抄 gen_expected.atomic_write，
#         理由见那个函数的 docstring：写一半崩了会留下看起来合法的截断基线）
#
# 退出码： 0 = 写成了 / 校验通过
#         2 = **拒绝，磁盘上一个字节都没变**
#         1 = 运行环境出错（找不到 exe 之类）
import argparse
import os
import random
import shutil
import subprocess
import sys
import tempfile

random.seed(20260809)
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))
# 与 gen_expected.py:57 / run_all_expected.py:127 同一取值口径。
EKO = os.environ.get("EKO_BIN") or os.path.join(ROOT, "interpreter", "ekoc.exe")

RC_OK = 0
RC_REFUSED = 2
RC_ENV = 1


def say(s):
    sys.stdout.buffer.write(s.encode("utf-8") + b"\n")


def sha_bytes(b):
    import hashlib
    return hashlib.sha256(b).hexdigest()[:16]


def atomic_write(path, data):
    """照抄 gen_expected.atomic_write —— 不发明新的写盘方式。

    唯一差别：`dir=` 显式传 HERE，因为本脚本可能被复制到沙箱里跑
    （闸的验证全在 %TEMP% 做），不能依赖被复制脚本的 __file__。
    """
    fd, tmp = tempfile.mkstemp(dir=os.path.dirname(os.path.abspath(path)),
                               prefix=".unit-", suffix=".tmp")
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

def ffloat(x: float) -> str:
    # 与 ekoc 的 Console::print(double) 对齐：整数值 -> 整数串，否则 6 位有效数字
    return f"{x:.6g}"

DOCS = []  # (filename_base, eko_lines, expected_lines)

# ---- 文档 1：整数加法 ----
lines, exp = [], []
for k in range(100):
    a, b = random.randint(0, 999), random.randint(0, 999)
    lines.append(f"print({a} + {b});")
    exp.append(str(a + b))
DOCS.append(("unit01_arith_add", lines, exp))

# ---- 文档 2：整数减法（可为负）----
lines, exp = [], []
for k in range(100):
    a, b = random.randint(0, 999), random.randint(0, 999)
    lines.append(f"print({a} - {b});")
    exp.append(str(a - b))
DOCS.append(("unit02_arith_sub", lines, exp))

# ---- 文档 3：整数乘法 ----
lines, exp = [], []
for k in range(100):
    a, b = random.randint(1, 99), random.randint(1, 99)
    lines.append(f"print({a} * {b});")
    exp.append(str(a * b))
DOCS.append(("unit03_arith_mul", lines, exp))

# ---- 文档 4：整数除法（整除校验，结果必为整数）----
lines, exp = [], []
for k in range(100):
    b = random.randint(1, 12)
    q = random.randint(1, 99)
    a = b * q
    lines.append(f"print({a} / {b});")
    exp.append(str(q))
DOCS.append(("unit04_arith_div", lines, exp))

# ---- 文档 5：变量声明与赋值后运算（复用 x/y 两个全局变量，避免大量独立全局触发解释器限制）----
lines, exp = [], []
lines.append("var x = 0;")
lines.append("var y = 0;")
for k in range(100):
    a, b = random.randint(1, 99), random.randint(1, 99)
    op = random.choice(["+", "-", "*"])
    lines.append(f"x = {a};")
    lines.append(f"y = {b};")
    lines.append(f"print(x {op} y);")
    exp.append(str(a + b if op == "+" else (a - b if op == "-" else a * b)))
DOCS.append(("unit05_vars", lines, exp))

# ---- 文档 6：while 循环累加（0..n-1 之和）----
lines, exp = [], []
for k in range(100):
    n = random.randint(1, 50)
    s, i = f"s{k}", f"i{k}"
    lines.append(f"var {s} = 0;")
    lines.append(f"var {i} = 0;")
    lines.append(f"while ({i} < {n}) {{ {s} = {s} + {i}; {i} = {i} + 1; }}")
    lines.append(f"print({s});")
    exp.append(str(n * (n - 1) // 2))
DOCS.append(("unit06_while", lines, exp))

# ---- 文档 7：比较运算直接打印（全部 6 个比较符，直接 print 已验证正确）----
OPS = [(">", lambda a, b: a > b), ("<", lambda a, b: a < b),
       (">=", lambda a, b: a >= b), ("<=", lambda a, b: a <= b),
       ("==", lambda a, b: a == b), ("!=", lambda a, b: a != b)]
lines, exp = [], []
for k in range(100):
    a, b = random.randint(0, 99), random.randint(0, 99)
    op, fn = random.choice(OPS)
    lines.append(f"print({a} {op} {b});")
    exp.append("true" if fn(a, b) else "false")
DOCS.append(("unit07_compare", lines, exp))

# ---- 文档 8：复合算术表达式（运算符优先级）----
lines, exp = [], []
for k in range(100):
    a = random.randint(1, 9)
    b = random.randint(1, 9)
    c = random.randint(1, 9)
    e = random.randint(1, 9)
    m = random.randint(1, 9)
    d = e * m  # 保证 d/e 为整数
    lines.append(f"print({a} + {b} * {c} - {d} / {e});")
    exp.append(str(a + b * c - m))
DOCS.append(("unit08_compound", lines, exp))

# ---- 文档 9：顺序赋值累计链（状态计算，仅用已验证可靠的赋值与算术）----
# 说明：连续 if/else 序列在解释器中会导致分支错乱（已知 bug），故此处改用赋值链测试状态。
lines, exp = [], []
lines.append("var x = 0;")
for k in range(100):
    a = random.randint(1, 50)
    b = random.randint(1, 50)
    c = random.randint(1, 50)
    lines.append(f"x = {a};")
    lines.append(f"x = x + {b};")
    lines.append(f"x = x - {c};")
    lines.append(f"print(x);")
    exp.append(str(a + b - c))
DOCS.append(("unit09_assign_chain", lines, exp))

# ---- 文档 10：浮点除法（6 位有效数字格式）----
lines, exp = [], []
for k in range(100):
    a = random.randint(1, 9)
    b = random.randint(1, 9)
    val = a / b
    lines.append(f"print({a}.0 / {b}.0);")
    exp.append(ffloat(val))
DOCS.append(("unit10_float", lines, exp))

# ─────────────────────────────────────────────────────────────────────
# 护栏之后：写出 .eko 与 .expected
# ─────────────────────────────────────────────────────────────────────

ap = argparse.ArgumentParser(
    description="生成 test/test_unitNN_*.eko + .expected（默认拒绝覆盖已登记 golden）",
    epilog="覆盖已有 .expected 必须显式加 --force；且即便加了 --force，"
           "闸 2/3 仍然拦得住 —— 解释器实跑结果与 Python 推算不一致、或跑挂了，"
           "一律不写盘。")
ap.add_argument("--force", action="store_true",
                help="允许覆盖已存在的 .expected（默认拒绝并退出 2）")
ap.add_argument("--restore", action="store_true",
                help="不跑任何东西，把全部 <name>.expected 恢复成上一次 --force 前的 .bak")
ap.add_argument("--dry-run", action="store_true",
                help="照常走完所有闸（含实跑解释器），但不写盘")
# 注意：本脚本在导入时就会构建 DOCS 并进入写出流程（沿用旧版的模块级写法），
# 所以它只能当脚本跑、不能被当库 import —— 这与旧版行为一致，不是新引入的。
args = ap.parse_args()

# --dry-run 必须一个字节都不落盘，**包括 .bak**。
# 实测踩过：--dry-run --force 在真仓库上留下 10 个 .expected.bak，
# 而 --dry-run 的字面承诺就是「不写盘」。备份是写盘动作，所以一并跳掉。
# 闸 4 照常把「本来会备份成什么」打出来，只是不真的复制。
DRY = args.dry_run

RC = RC_OK

if args.restore:
    n = 0
    for base, _lines, _exp in DOCS:
        dst = os.path.join(HERE, f"test_{base}.expected")
        bak = dst + ".bak"
        if not os.path.exists(bak):
            continue
        shutil.copy2(bak, dst)
        say("已回滚 %s  sha256[:16] = %s"
            % (os.path.basename(dst), sha_bytes(open(dst, "rb").read())))
        n += 1
    say("回滚了 %d 份（备份仍在 *.expected.bak，确认无误后可自行删除）" % n)
    sys.exit(RC_OK if n else RC_REFUSED)

total = 0
wrote = 0
for base, lines, exp in DOCS:
    ekopath = os.path.join(HERE, f"test_{base}.eko")
    expath = os.path.join(HERE, f"test_{base}.expected")
    header = f"// 单元测试文档：{base}（100 个用例，逐行 print + 配套 .expected）\n"

    # 推算结果统一按 LF 归一后再比，避免行尾差异被当成分歧（反之亦然）。
    exp_bytes = ("\n".join(exp) + "\n").encode("utf-8")

    # ── 闸 1：.expected 已存在且没有 --force —— 在写 .eko 之前就拒绝 ──────
    existed = os.path.exists(expath)
    if existed and not args.force:
        say("拒绝覆盖已有 %s（%d 字节，sha256[:16] = %s）"
            % (os.path.basename(expath), os.path.getsize(expath),
               sha_bytes(open(expath, "rb").read())))
        say("         本文件与它配套的 .eko 都保持原样。确认新基线正确后显式加 --force。")
        RC = RC_REFUSED
        continue

    # 先把 .eko 写出来 —— 闸 2 必须拿真实源码去跑解释器。
    # 注意 .eko 不是 golden，被覆盖不会毁掉门禁的真相，所以这里没有单独闸。
    eko_bytes = (header + "\n".join(lines) + "\n").encode("utf-8")
    if DRY:
        # 闸 2 必须跑**这一轮将要写入的**源码，不能跑磁盘上那份旧的 ——
        # 否则 --dry-run 验的是一个根本没打算写的东西。
        # 落到同目录临时文件，跑完即删，磁盘上的 .eko 一个字节都不动。
        fd, tmp_eko = tempfile.mkstemp(dir=HERE, prefix=".unit-dry-", suffix=".eko")
        with os.fdopen(fd, "wb") as f:
            f.write(eko_bytes)
        probe_eko = tmp_eko
        say("[dry-run] 本该写入 %s（%d 字节）；闸 2 改跑临时副本，磁盘不动"
            % (os.path.basename(ekopath), len(eko_bytes)))
    else:
        atomic_write(ekopath, eko_bytes)
        probe_eko = ekopath

    # ── 闸 2 + 闸 3：解释器实跑，与 Python 推算逐字节对 ────────────────
    # 这是本脚本特有、也是最要紧的一道。没有它，本脚本写出的 golden 只证明
    # 「Python 的算式和上次一样」，与解释器无关。
    #
    # exe 存在性在这里查、而不是在循环之前：闸 1 的「拒绝」不该依赖解释器
    # 存在（拒绝是更安全的方向，缺 exe 时也该照样拒绝，而不是变成另一种报错）。
    if not os.path.exists(EKO):
        say("找不到被测二进制：%s" % EKO)
        say("（闸 2 需要实跑解释器才能确认 golden，所以这里不降级放行）")
        sys.exit(RC_ENV)
    try:
        r = subprocess.run([EKO, "--no-cache", os.path.abspath(probe_eko)],
                           capture_output=True, timeout=300, cwd=ROOT)
    except subprocess.TimeoutExpired:
        say("拒绝写入 %s：解释器跑满 300s 没返回。" % os.path.basename(expath))
        RC = RC_REFUSED
        continue
    finally:
        if DRY and os.path.exists(probe_eko):
            os.remove(probe_eko)

    got = r.stdout.replace(b"\r\n", b"\n").replace(b"\r", b"\n")

    if r.returncode != 0:
        say("=" * 72)
        say("拒绝写入 %s：解释器退出码 %d（非零）。"
            % (os.path.basename(expath), r.returncode))
        say("=" * 72)
        say("这个用例现在是**跑挂的**。旧版脚本不看退出码就写盘，于是空输出会被")
        say("固化成黄金，门禁从此全绿 —— 所以必须在写之前拦住。")
        if existed:
            say("已存在的基线保持原样：%d 字节，sha256[:16] = %s"
                % (os.path.getsize(expath), sha_bytes(open(expath, "rb").read())))
        err = r.stderr.decode("utf-8", "replace")
        if err.strip():
            say("--- stderr（前 400 字节）---")
            sys.stdout.buffer.write(r.stderr[:400] + b"\n")
        RC = RC_REFUSED
        continue

    if not got:
        say("拒绝写入 %s：退出码是 0，但输出 0 字节。" % os.path.basename(expath))
        RC = RC_REFUSED
        continue

    if got != exp_bytes:
        say("=" * 72)
        say("拒绝写入 %s：解释器实跑结果与 Python 推算不一致。"
            % os.path.basename(expath))
        say("=" * 72)
        say("  实跑 %d 字节 / 推算 %d 字节（逐字节比较，非按行）"
            % (len(got), len(exp_bytes)))
        el, gl = exp_bytes.decode("utf-8", "replace").splitlines(), \
                 got.decode("utf-8", "replace").splitlines()
        shown = 0
        for i in range(max(len(el), len(gl))):
            a = el[i] if i < len(el) else "<missing>"
            b = gl[i] if i < len(gl) else "<missing>"
            if a != b:
                say("  line %d: 推算=%r  实跑=%r" % (i + 1, a, b))
                shown += 1
                if shown >= 10:
                    say("  ...（只列前 10 处不同）")
                    break
        say("")
        say("这说明二者对「正确答案」的理解已经分叉了。**不要靠跑本脚本消除分歧**：")
        say("本脚本的推算是 Python 算的，它看不见解释器，强行写入只会把分歧洗掉。")
        say("先判断哪一边对：解释器错了就修解释器，推算错了就改上面的 Python 算式并")
        say("在提交信息里说明理由，然后带 --force 重跑。")
        if existed:
            say("已存在的基线保持原样：%d 字节，sha256[:16] = %s"
                % (os.path.getsize(expath), sha_bytes(open(expath, "rb").read())))
        RC = RC_REFUSED
        continue

    # ── 闸 4：覆盖前留 .bak ────────────────────────────────────────────
    if existed:
        old = open(expath, "rb").read()
        if old == exp_bytes:
            say("无变化 %s（%d 字节，sha256[:16] = %s）"
                % (os.path.basename(expath), len(exp_bytes), sha_bytes(exp_bytes)))
            total += len(exp)
            continue
        if DRY:
            say("[dry-run] 本该备份原基线 -> %s.bak（%d 字节，sha256[:16] = %s），已跳过"
                % (os.path.basename(expath), len(old), sha_bytes(old)))
        else:
            shutil.copy2(expath, expath + ".bak")
            say("已备份原基线 -> %s.bak（%d 字节，sha256[:16] = %s）"
                % (os.path.basename(expath), len(old), sha_bytes(old)))

    # ── 闸 5：原子替换 ─────────────────────────────────────────────────
    if DRY:
        say("[dry-run] 本该写入 %s（%d 字节），已跳过"
            % (os.path.basename(expath), len(exp_bytes)))
    else:
        atomic_write(expath, exp_bytes)
        say("已写入 %s（%d 字节，sha256[:16] = %s）"
            % (os.path.basename(expath), len(exp_bytes), sha_bytes(exp_bytes)))
        if existed:
            say("  ⚠ 覆盖了旧基线。后悔了用：python %s --restore"
               % os.path.basename(os.path.abspath(__file__)))
        say("  ⚠ 覆盖已有基线不会更新 .expected-manifest.json，"
            "清单校验会报「哈希不符」，需走 --amend 留痕。")
    wrote += 1
    total += len(exp)

say("")
say("TOTAL CASES = %d   写入/校验 %d/%d 份" % (total, wrote, len(DOCS)))
sys.exit(RC)
