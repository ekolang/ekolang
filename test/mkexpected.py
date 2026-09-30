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
"""
import io, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
EKOC = os.path.join(ROOT, 'interpreter', 'ekoc.exe')


def run(args, timeout):
    return subprocess.run(args, cwd=ROOT, capture_output=True, timeout=timeout)


def main(names):
    if not os.path.exists(EKOC):
        sys.exit('ekoc.exe not found; build it first')
    rc = 0
    for name in names:
        src = os.path.join('test', name + '.eko')
        v = run([EKOC, '--no-cache', src], 600)
        if v.returncode != 0:
            sys.stdout.buffer.write(b'VM failed on ' + name.encode() + b':\n')
            sys.stdout.buffer.write(v.stdout[:2000] + v.stderr[:2000])
            rc = 1
            continue

        out = os.path.join(HERE, name + '.expected')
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
    argv = sys.argv[1:]
    if not argv:
        argv = sorted(f[:-4] for f in os.listdir(os.path.join(HERE, 'test'))
                       if f.endswith('.eko') and not f.startswith('_')
                       and not os.path.exists(os.path.join(HERE, 'test', f[:-4] + '.expected')))
        sys.stdout.buffer.write(
            ('no names given; regenerating the %d file(s) with no .expected\n'
             % len(argv)).encode())
    sys.exit(main(argv))
