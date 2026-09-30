#!/usr/bin/env python
"""Check that arity mismatches are **compile errors** on both backends.

    python test/check_arity.py

Why this isn't an `.expected` test: a compile error means the program produces
no stdout to compare. `run_all_expected.py` compares output text, so it can only
ever pin behaviour that runs. These cases are about programs that must *fail*,
so they need their own driver.

Why arity mismatches must be errors at all
------------------------------------------
    func one(a) { return a }
    print(one(1, 2, 3))

The VM used to print `1` — the extra arguments were silently dropped. Worse, on
the *under*-supply side the VM's op_call call_cache path printed

    OP_CALL: arity mismatch (expected 3, got 0)

and then `return 0`, i.e. it treated a broken program as a successful run, with
process exit code 0. The native backend meanwhile failed in g++ ("too many
arguments"). Two backends disagreeing about whether the program is even valid is
worse than either behaviour alone: a script checking exit codes sees success.

So the rule now is: a mismatched call is a compile error, on both backends.

The arity of a *forward-referenced* function is read from a slot reserved by
prescanGlobals before that function's body was compiled. That path is easy to
get wrong (it once counted every function as taking 0 arguments, so every
mutually-recursive call site reported "needs 0 arguments"), so the last two
cases below call a function defined *later* in the file.
"""

import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
EKOC = os.path.join(ROOT, 'interpreter', 'ekoc.exe')

# (name, source, must_succeed)
# must_succeed=True  -> both backends must run it and agree on stdout.
# must_succeed=False -> both backends must reject it with a non-zero exit code.
CASES = [
    ('ok-exact',
     'func two(a, b) { return a + b }\nprint(two(1, 2))\n', True),
    ('ok-zero-arg',
     'func zero() { return 7 }\nprint(zero())\n', True),
    ('ok-forward-arity',
     'func caller() { return callee(5) }\nfunc callee(a) { return a }\n'
     'print(caller())\n', True),
    ('ok-mutual-recursion',
     'func isEven(n) {\n  if n == 0 { return true }\n  return isOdd(n - 1)\n}\n'
     'func isOdd(n) {\n  if n == 0 { return false }\n  return isEven(n - 1)\n}\n'
     'print(isEven(10))\n', True),
    ('err-too-many',
     'func one(a) { return a }\nprint(one(1, 2, 3))\n', False),
    ('err-too-few',
     'func two(a, b) { return a + b }\nprint(two(1))\n', False),
    ('err-none-when-one-needed',
     'func one(a) { return a }\nprint(one())\n', False),
    ('err-forward-too-many',
     'func caller() { return callee(1, 2) }\nfunc callee(a) { return a }\n'
     'print(caller())\n', False),
    ('err-forward-too-few',
     'func caller() { return callee() }\nfunc callee(a) { return a }\n'
     'print(caller())\n', False),
]


def run(args, timeout):
    return subprocess.run(args, cwd=ROOT, capture_output=True, timeout=timeout)


# Paths are relative to ROOT because run() sets cwd=ROOT, so they must start
# with test/. Getting this wrong makes every case "pass" for the wrong reason:
# the compiler reports "无法打开文件" and exits non-zero, which looks exactly
# like the compile error these negative cases are asserting.
def rel(name):
    return os.path.join('test', '_arity', name + '.eko')


def main():
    os.makedirs(os.path.join(HERE, '_arity'), exist_ok=True)
    passed = failed = 0

    for name, src, should_run in CASES:
        path = os.path.join(HERE, '_arity', name + '.eko')
        with open(path, 'wb') as f:
            f.write(src.encode('utf-8'))

        vm = run([EKOC, '--no-cache', rel(name)], 60)
        nat = run([EKOC, '--no-cache', '--target=native', rel(name)], 120)

        if should_run:
            # Both must succeed and agree. Exit code 4294967295 means
            # std::system() couldn't launch the process at all — resource
            # contention noise, not a semantic result. Retry once.
            if vm.returncode == 4294967295 or nat.returncode == 4294967295:
                vm = run([EKOC, '--no-cache', rel(name)], 60)
                nat = run([EKOC, '--no-cache', '--target=native', rel(name)], 120)
            ok = (vm.returncode == 0 and nat.returncode == 0 and
                  vm.stdout == nat.stdout)
            detail = ''
            if not ok:
                detail = ('rc vm=%s nat=%s' % (vm.returncode, nat.returncode) +
                          (' | stdout differs' if vm.stdout != nat.stdout else ''))
                sys.stdout.buffer.write(
                    ('  VM out: %r\n  NAT out: %r\n'
                     % (vm.stdout[:200], nat.stdout[:200])).encode('utf-8'))
        else:
            # Both must reject it. A mismatched call is a compile error, so
            # neither backend may exit 0 — that was the old VM behaviour.
            ok = vm.returncode != 0 and nat.returncode != 0
            detail = '' if ok else ('rc vm=%s nat=%s'
                                    % (vm.returncode, nat.returncode))
            # A non-zero exit alone isn't proof. "无法打开文件" also exits
            # non-zero, so require the diagnostic to actually be about the
            # argument count on the VM side, and about arguments on the
            # native side (g++ words it "too many/too few arguments").
            if ok:
                vmsg = (vm.stderr + vm.stdout).decode('utf-8', 'replace')
                nmsg = (nat.stderr + nat.stdout).decode('utf-8', 'replace')
                if '个参数' not in vmsg:
                    ok, detail = False, 'VM 未报参数个数错误: ' + first_line(vmsg)
                elif 'argument' not in nmsg:
                    ok, detail = False, 'NATIVE 未报参数错误: ' + first_line(nmsg)
                else:
                    sys.stdout.buffer.write(
                        ('    VM: %s\n' % first_line(vmsg)).encode('utf-8'))

        if ok:
            passed += 1
            sys.stdout.buffer.write(('[PASS] %s\n' % name).encode('utf-8'))
        else:
            failed += 1
            sys.stdout.buffer.write(
                ('[FAIL] %s  %s\n' % (name, detail)).encode('utf-8'))

    print('\n==== arity: %d passed / %d failed ====' % (passed, failed))
    return 1 if failed else 0


def first_line(blob):
    # Accepts bytes or str: call sites hand over already-decoded text.
    if isinstance(blob, bytes):
        blob = blob.decode('utf-8', 'replace')
    line = blob.splitlines()
    return line[0][:100] if line else ''


if __name__ == '__main__':
    sys.exit(main())
