"""Regenerate a test/<name>.expected from the VM, and show the native output next to it.

    python test/mkexpected.py test_multi_assign

Why a script instead of `prog.eko > prog.expected`:

  * `Out-File -Encoding utf8` writes a **BOM**, and the parser then rejects the
    .eko file with "语法错误 [1:1]" / "非法字符". (The `write` tool keeps an
    existing BOM too, so a file written once by PowerShell stays broken.)
  * plain `>` encodes stdout with the **system code page**, which turns every
    Chinese character into U+FFFD. Any expected file with non-ASCII output
    would silently bake in mojibake.

subprocess.run(capture_output=True) gets the raw bytes, so neither trap applies.

The golden file always comes from the **VM**, never from native: the VM is the
reference implementation, and the whole point of <name>.expected is to catch
native drifting away from it. If the two outputs differ, the native run is
shown below and this script exits 1.

默认**只允许新建** .expected;已存在时必须显式 `--force` 才覆盖。
理由:本脚本是无条件用 VM 输出覆盖 golden,之后才跑 native 对比并报
DIVERGED —— 也就是说「VM 跑挂了」这件事不会阻止覆盖。「顺手跑一下」
就能把当前错误行为固化成基线,所以覆盖必须是一个需要主动敲字的决定。

不带名字运行(批量模式)只处理**还没有** .expected 的 .eko,天然不会覆盖。
"""
import argparse, io, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
# 与 run_all_expected.py:38 同一取值口径:EKO_BIN 优先,其次 interpreter/ekoc.exe。
# (原实现写死 interpreter/ekoc.exe,是全仓唯一不能换被测二进制的 runner。)
EKOC = os.environ.get('EKO_BIN') or os.path.join(ROOT, 'interpreter', 'ekoc.exe')


def run(args, timeout):
    return subprocess.run(args, cwd=ROOT, capture_output=True, timeout=timeout)


def main(names, force):
    if not os.path.exists(EKOC):
        sys.exit('ekoc.exe not found; build it first')
    rc = 0
    for name in names:
        out = os.path.join(HERE, name + '.expected')
        if os.path.exists(out) and not force:
            # 在跑 VM 之前就拒绝:否则一个 --target=native 要白等 20 分钟。
            sys.stdout.buffer.write(
                ('refusing to overwrite existing test/%s.expected\n'
                 '         确认新输出确实正确后,显式加 --force 重跑。\n'
                 % name).encode())
            rc = 1
            continue
        src = os.path.join('test', name + '.eko')
        v = run([EKOC, '--no-cache', src], 600)
        if v.returncode != 0:
            sys.stdout.buffer.write(b'VM failed on ' + name.encode() + b':\n')
            sys.stdout.buffer.write(v.stdout[:2000] + v.stderr[:2000])
            rc = 1
            continue

        io.open(out, 'wb').write(v.stdout)
        sys.stdout.buffer.write(
            ('wrote test/%s.expected (%d bytes)\n' % (name, len(v.stdout))).encode())

        # Native needs to compile C++ first, hence the generous timeout.
        n = run([EKOC, '--no-cache', '--target=native', src], 1200)
        same = n.stdout == v.stdout
        sys.stdout.buffer.write(b'--- VM ---\n' + v.stdout)
        sys.stdout.buffer.write(
            ('--- native (exit %d) ---\n' % n.returncode).encode() + n.stdout[:2000])
        if n.stderr:
            sys.stdout.buffer.write(b'--- native stderr ---\n' + n.stderr[:3000])
        sys.stdout.buffer.write(('--- %s: %s ---\n' % (name, 'MATCH' if same
                                                     else 'DIVERGED')).encode())
        if not same or n.returncode != 0:
            rc = 1
    return rc


if __name__ == '__main__':
    ap = argparse.ArgumentParser(
        description='用 VM 实跑生成 test/<name>.expected,并与 native 输出对照'
                    '(默认拒绝覆盖已有基线)',
        epilog='覆盖已有 .expected 必须显式加 --force。golden 是门禁里唯一'
               '人工审过的真相,误覆盖等于把当前行为固化成正确。')
    ap.add_argument('names', nargs='*', help='用例名(省略 .eko 后缀);'
                                            '不给则处理所有缺 .expected 的 .eko')
    ap.add_argument('--force', action='store_true',
                    help='允许覆盖已存在的 .expected(默认拒绝并退出非 0)')
    args = ap.parse_args()

    argv = args.names
    if not argv:
        argv = sorted(f[:-4] for f in os.listdir(os.path.join(HERE, 'test'))
                       if f.endswith('.eko') and not f.startswith('_')
                       and not os.path.exists(os.path.join(HERE, 'test', f[:-4] + '.expected')))
        sys.stdout.buffer.write(
            ('no names given; generating the %d file(s) with no .expected\n'
             % len(argv)).encode())
    sys.exit(main(argv, args.force))
