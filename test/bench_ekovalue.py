#!/usr/bin/env python3
"""bench_ekovalue.py -- measure what the EkoValue slimming actually bought.

eko_runtime.h 的 EkoValue 从 80 字节（全字段并排）压成 16 字节
（8 字节 payload union + 独立 tag 字段）。头文件里那几处写着实测数字的注释
（tag 为什么必须独立、短串为什么必须内联）都出自这个脚本，所以它得能复现，
不能只是一句"实测快 2.8 倍"。

做法：拿**同一份**生成代码，分别对两份 eko_runtime.h 编译计时 ——
  * 现行版本（interpreter/backends/eko_runtime.h）
  * 80 字节基线（由现行版本机械改回去：只换 struct 的表示层，其余
    语义修正、反例注释、函数体全部保持一致，这样测出来的差就是布局的差）

探针（都在同目录）：
  probe_speed_loop    纯整数空循环，测循环/寄存器开销
  probe_speed_arith   算术累加，测数值运算
  probe_speed_str     4 字节短串，测内联路径（≤7 字节一次分配都不做）
  probe_speed_str12   16 字节串，测**落堆**的那一档。这一档同时是时间上的
                      退步（慢约 16%）和内存上的退步（80 字节版本的
                      std::string 是真成员、析构时释放堆缓冲；16 字节版本
                      没有析构，new 出来的串永不回收 —— 实测 3.5MB vs 243MB）。
                      钉在这里，免得以后有人「顺手优化」掉内联时没人发现。

用法：
    python test/bench_ekovalue.py            # 跑全部探针
    python test/bench_ekovalue.py --rss      # 顺带报峰值工作集（看泄漏）
    python test/bench_ekovalue.py --selftest # 只跑 EkoValue 归属的单元测试
"""
import io
import os
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..'))
RUNTIME = os.path.join(ROOT, 'interpreter', 'backends')
EKOC = os.path.join(ROOT, 'interpreter', 'ekoc.exe')

PROBES = ['probe_speed_loop', 'probe_speed_arith', 'probe_speed_str', 'probe_speed_str12']
REPS = 5

NL = chr(10)


# ── 80 字节基线：只把 EkoValue 的表示层换回去 ──────────────────────────
#
# 注意 asStr() 在基线里也返回 std::string_view、string_() 也收 string_view：
# 两边的**接口**保持一致，差别只在表示层。否则测出来的是 API 差异，不是布局差异。
BASELINE_STRUCT = '''struct EkoValue {
    enum class T { INT, NUM, BOOL, STR, NIL, OBJECT } type;
    long long inum = 0;
    double num = 0;
    bool boolean = false;
    std::string str;
    EkoVec* vecPtr = nullptr;
    EkoMap* mapPtr = nullptr;

    EkoValue() : type(T::NIL) {}
    static EkoValue integer(long long v) { EkoValue x; x.type = T::INT; x.inum = v; return x; }
    static EkoValue number(double v)    { EkoValue x; x.type = T::NUM; x.num = v; return x; }
    static EkoValue boolean_(bool b)    { EkoValue x; x.type = T::BOOL; x.boolean = b; return x; }
    static EkoValue string_(std::string_view s) {
        EkoValue x; x.type = T::STR; x.str.assign(s); return x;
    }
    static EkoValue nil_() { return EkoValue(); }
    static EkoValue vec(EkoVec* v) { EkoValue x; x.type = T::OBJECT; x.vecPtr = v; return x; }
    static EkoValue map(EkoMap* m) { EkoValue x; x.type = T::OBJECT; x.mapPtr = m; return x; }

    bool isInt() const { return type == T::INT; }
    bool isNum() const { return type == T::INT || type == T::NUM; }
    bool isVec() const { return type == T::OBJECT && vecPtr != nullptr; }
    bool isMap() const { return type == T::OBJECT && mapPtr != nullptr; }
    bool isStr() const { return type == T::STR; }

    bool asBool() const { return boolean; }
    std::string_view asStr() const { return std::string_view(str); }
    EkoVec* vecp() const { return vecPtr; }
    EkoMap* mapp() const { return mapPtr; }
    double asNum() const {
        if (type == T::NUM) return num;
        if (type == T::INT) return static_cast<double>(inum);
        return 0.0;
    }
    long long asInt() const {
        if (type == T::INT) return inum;
        if (type == T::NUM) return static_cast<long long>(num);
        return 0;
    }
    bool isTrue() const {
        switch (type) {
            case T::NIL: return false;
            case T::BOOL: return boolean;
            case T::INT: return inum != 0;
            case T::NUM: return num != 0.0;
            case T::STR: case T::OBJECT: return true;
        }
        return false;
    }
};
static_assert(sizeof(EkoValue) == 80, "80-byte baseline layout");
'''


def make_baseline(dest_dir):
    os.makedirs(dest_dir, exist_ok=True)
    src = io.open(os.path.join(RUNTIME, 'eko_runtime.h'), encoding='utf-8').read()
    a = src.index('struct EkoValue {')
    b = src.index('static_assert(sizeof(EkoValue)')
    out = src[:a] + BASELINE_STRUCT
    # drop the live header's own 16-byte assert (its text ends in `);`, so match
    # to end of line rather than trying to balance the parens)
    out += re.sub(r'static_assert\(sizeof\(EkoValue\) == 16,[^\n]*', '', src[b:], count=1)

    i = out.index('// ' + '\u4e0e' + ' VM::printValue')
    head, body = out[:i], out[i:]

    # 16 字节版的调用点翻译回 80 字节版的字段名 / 标签名
    body = body.replace('switch (v.type()) {', 'switch (v.type) {')
    body = body.replace('out << (v.i ? "true" : "false");', 'out << (v.asBool() ? "true" : "false");')
    body = body.replace('out << v.i;', 'out << v.asInt();')
    body = body.replace('double f = v.d;', 'double f = v.asNum();')
    body = body.replace('a.i + b.i', 'a.asInt() + b.asInt()')
    body = body.replace('a.i - b.i', 'a.asInt() - b.asInt()')
    body = body.replace('a.i * b.i', 'a.asInt() * b.asInt()')
    body = body.replace('b.i != 0 ? EkoValue::integer(a.i / b.i)',
                        'b.asInt() != 0 ? EkoValue::integer(a.asInt() / b.asInt())')
    body = body.replace('EkoValue::integer(-a.i)', 'EkoValue::integer(-a.asInt())')
    body = body.replace('a.type() != b.type()', 'a.type != b.type')
    body = body.replace('switch (a.type()) {', 'switch (a.type) {')
    body = body.replace('EkoValue::boolean_(a.i == b.i)', 'EkoValue::boolean_(a.asBool() == b.asBool())')
    body = body.replace('        case EkoValue::T::VEC:  return EkoValue::boolean_(a.p == b.p);' + NL,
                        '        case EkoValue::T::OBJECT: return EkoValue::boolean_(a.vecp() == b.vecp()'
                        ' && a.mapp() == b.mapp());' + NL)
    body = body.replace('        case EkoValue::T::MAP:  return EkoValue::boolean_(a.p == b.p);' + NL, '')
    body = body.replace('        case EkoValue::T::INT:' + NL + '        case EkoValue::T::NUM:  break;',
                        '        case EkoValue::T::INT: break;' + NL + '        case EkoValue::T::NUM: break;')
    body = body.replace('        case EkoValue::T::VEC: {', '        case EkoValue::T::OBJECT: {' + NL + '          if (v.isVec()) {')
    body = body.replace(
        '            out << "]";' + NL + '            break;' + NL + '        }',
        '            out << "]";' + NL +
        '          } else if (v.isMap()) {' + NL +
        '            out << "{";' + NL +
        '            bool first = true;' + NL +
        '            v.mapp()->forEachInVMOrder([&](const std::string& k, const EkoValue& val) {' + NL +
        '                if (!first) out << ", ";' + NL +
        '                out << k << ": ";' + NL +
        '                eko_print_impl(out, val);' + NL +
        '                first = false;' + NL +
        '            });' + NL +
        '            out << "}";' + NL +
        '          }' + NL + '            break;' + NL + '        }')
    body = re.sub(r'        case EkoValue::T::MAP: \{\n            out << "\{";.*?\n            break;\n        \}\n',
                  '', body, flags=re.S)

    path = os.path.join(dest_dir, 'eko_runtime.h')
    io.open(path, 'w', encoding='utf-8', newline=NL).write(head + body)

    leftovers = re.findall(r'\.tag\b|\bv\.i\b|\bv\.d\b|\bv\.p\b|\ba\.i\b|\bb\.i\b|T::VEC|T::MAP',
                           head + body)
    if leftovers:
        sys.exit('baseline rewrite incomplete, leftover: %r' % (set(leftovers),))
    return dest_dir


def gen_cpp(probe, workdir):
    """AOT the probe once and keep the generated C++ (same code for both builds).

    产物不再落在 test/<probe>.gen.cpp，而是由 --artifacts 指定的位置（不加这个
    开关就是 <系统临时目录>/eko-native-<pid>/，见 main.cpp 的 nativeArtifactDir）。
    直接把 workdir 交给 --artifacts，于是这里恰好得到一个 <probe>.gen.cpp，
    不用再猜路径、也不用去正则解析 ekoc 的中文输出（消息一改就静默失效）。

    --emit-cpp 会在写完 .gen.cpp 之后立刻返回，根本不会去跑 g++，所以目录里
    不会多出 .native.exe。而 --artifacts 指定时 ekoc 不删任何东西，所以这里
    也不需要清理。
    """
    cpp = os.path.join(workdir, probe + '.gen.cpp')
    r = subprocess.run([EKOC, '--target=native', '--emit-cpp', '--keep-cpp',
                        '--artifacts', workdir, '--no-cache',
                        os.path.join('test', 'manual', probe + '.eko')],
                       capture_output=True, timeout=600, cwd=ROOT)
    if r.returncode != 0 or not os.path.exists(cpp):
        sys.stdout.buffer.write(('AOT failed for %s:\n' % probe).encode())
        sys.stdout.buffer.write(('  期望产物: %s\n' % cpp).encode('ascii', 'backslashreplace'))
        sys.stdout.buffer.write(r.stderr.decode('utf-8', 'replace')[:2000].encode('ascii', 'backslashreplace'))
        sys.exit(1)
    return cpp


def build(cpp, incdir, exe):
    r = subprocess.run(['g++', '-std=c++17', '-O2', '-I', incdir, '-o', exe, cpp],
                       capture_output=True, timeout=900)
    if r.returncode != 0:
        # Windows consoles here are GBK; the compiler output can hold anything.
        # Never let an encoding error hide the real diagnostic.
        msg = r.stderr.decode('utf-8', 'replace')[:4000]
        sys.stdout.buffer.write(b'BUILD FAILED ' + incdir.encode() + b'\n')
        sys.stdout.buffer.write(msg.encode('ascii', 'backslashreplace'))
        sys.stdout.buffer.flush()
        sys.exit(1)


def timeit(exe):
    ts, out = [], ''
    for _ in range(REPS):
        t0 = time.perf_counter()
        r = subprocess.run([exe], capture_output=True, timeout=600)
        ts.append(time.perf_counter() - t0)
        out = r.stdout.decode('utf-8', 'replace').strip()
    return min(ts), statistics.median(ts), out


def peak_rss_mb(exe):
    """Peak working set of one run. Uses a temp .ps1 because the command line
    cannot be passed through PowerShell reliably from here."""
    ps = os.path.join(os.path.dirname(exe), '_rss.ps1')
    io.open(ps, 'w', encoding='ascii', newline=NL).write(
        'param([string]$Exe)' + NL +
        '$p = Start-Process -FilePath $Exe -PassThru -NoNewWindow' + NL +
        '$peak = 0' + NL +
        'while (-not $p.HasExited) {' + NL +
        '  try { $p.Refresh(); if ($p.PeakWorkingSet64 -gt $peak) { $peak = $p.PeakWorkingSet64 } }'
        ' catch { break }' + NL +
        '  Start-Sleep -Milliseconds 20' + NL +
        '}' + NL +
        'Write-Output ([math]::Round($peak / 1MB, 1))' + NL)
    r = subprocess.run(['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ps,
                        '-Exe', exe], capture_output=True, timeout=900)
    try:
        return r.stdout.decode('ascii', 'replace').strip().splitlines()[-1]
    except Exception:
        return '?'


def selftest():
    """Compile and run test_ekovalue_mem.cpp -- ownership / aliasing / move.

    Separate from the probes on purpose: the probes measure time and RSS, this
    one measures whether the refcount arithmetic is right. Both matter, neither
    substitutes for the other.
    """
    cpp = os.path.join(HERE, 'test_ekovalue_mem.cpp')
    workdir = tempfile.mkdtemp(prefix='ekovalue_selftest_')
    try:
        exe = os.path.join(workdir, 'selftest.exe')
        build(cpp, RUNTIME, exe)
        r = subprocess.run([exe], capture_output=True, timeout=300)
        sys.stdout.buffer.write(r.stdout)
        sys.stdout.buffer.write(r.stderr)
        sys.stdout.buffer.flush()
        if r.returncode != 0:
            sys.stdout.buffer.write(b'\nselftest FAILED\n')
            return 1
        return 0
    finally:
        shutil.rmtree(workdir, ignore_errors=True)


def main():
    want_rss = '--rss' in sys.argv
    if '--selftest' in sys.argv:
        sys.exit(selftest())

    if not os.path.exists(EKOC):
        sys.exit('ekoc.exe not found; build it first')

    workdir = tempfile.mkdtemp(prefix='ekovalue_bench_')
    try:
        baseline_dir = make_baseline(os.path.join(workdir, 'baseline'))
        hdr = '%-22s %12s %12s %10s' % ('probe', '80B', '16B', 'speedup')
        if want_rss:
            hdr += ' %16s' % 'RSS 80B/16B'
        print(hdr)
        print('-' * len(hdr))

        for probe in PROBES:
            cpp = gen_cpp(probe, workdir)
            row = {}
            outs = []
            for label, incdir in (('80B', baseline_dir), ('16B', RUNTIME)):
                exe = os.path.join(workdir, probe + '.' + label + '.exe')
                build(cpp, incdir, exe)
                mn, _, out = timeit(exe)
                row[label] = (mn, exe)
                outs.append(out)

            line = '%-22s %11.3fs %11.3fs %9.2fx' % (
                probe, row['80B'][0], row['16B'][0], row['80B'][0] / row['16B'][0])
            if want_rss:
                a = peak_rss_mb(row['80B'][1])
                b = peak_rss_mb(row['16B'][1])
                line += ' %10s / %4s MB' % (a, b)
            line += '   %s' % ('same output' if outs[0] == outs[1]
                               else 'DIFFER %r vs %r' % (outs[0], outs[1]))
            print(line)
    finally:
        shutil.rmtree(workdir, ignore_errors=True)


main()
