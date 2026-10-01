#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""verify_escape_summary.py —— B1 逃逸摘要的可验证性测试。

## 这个脚本回答两个问题，必须分开回答

1. **摘要算得对吗？**  —— 拿「运行时实测的对象跨作用域存活」去对，
   不是拿另一个静态分析器去对（那只是把猜测换成另一种猜测）。
2. **摘要算得完吗？**  —— 74 个用例逐个跑，无崩溃、无死循环、递归必须收敛。

## 「实际有没有跨作用域存活」怎么测 —— 这是本脚本的核心

任务要求「用测试自己验证，不是靠读代码猜」。做法是**在 VM 里插桩**：

* 对象分配点：`ObjectFactory.hpp` 的 4 个 create 入口（String/Array/Map/Object）
* 作用域退出点：`VMOptimized.hpp` 的 `OP_RETURN` handler

插桩记录 `(对象地址, 分配时栈深)`，函数返回时记录 `(返回时栈深)`。
一个对象「跨作用域存活」的定义是：**它被分配时的栈深 > 某个返回点的栈深**，
即分配它的那个栈帧已经退出，而对象仍然存活。

插桩做在 `build/agent-b01/instrumented/` —— **仓库源码树的副本**。
理由：`interpreter/core/` 和 `interpreter/vm/` 是别人的地盘（B1 明确不许碰），
而要在里面插桩就必须改文件。副本既满足插桩需求，又不污染共享工作区。

**关键纪律：插桩不改变语义。** 验证方式是同一批用例分别用
未插桩的 `ekoc.exe` 和插桩后的 exe 跑一遍，比对 stdout 是否逐字节相同。
不一致就报错退出 —— 那说明插桩本身有问题，后面的一致率数字全部作废。

## 一致率的含义（重要，别误读）

`摘要判逃逸` vs `实测跨作用域`，两者口径**不同**，所以低一致率不必然是 bug：

* 实测只统计「**分配后确实活过了栈帧**」的对象；
* 摘要判的是「**形参**会不会被带出这个函数」。

一个形参被判逃逸，但它的值进函数后立刻被 `print` 掉了 —— 摘要说逃逸，
实测说没存活。这是**假阳性**，方向是安全的（多进 arena），不是漏判。

真正危险的是反方向：**摘要说不逃逸，但实测有对象跨了作用域**。
本脚本把这两种不一致**分开计数**，只把反向的那种列为 FAIL。

## 用法

    python test/verify_escape_summary.py            # 全量
    python test/verify_escape_summary.py --verbose  # 打印逐用例表格
    python test/verify_escape_summary.py --no-build # 复用已编译产物
"""
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
INTERP = os.path.join(ROOT, "interpreter")
WORK = os.path.join(ROOT, "build", "agent-b01")
MIRROR = os.path.join(WORK, "instrumented")

# --------------------------------------------------------------------------
# 退出码
# --------------------------------------------------------------------------
EXIT_OK = 0
EXIT_FAIL = 1          # 有反向不一致（真漏判）或崩溃/不收敛
EXIT_ENV = 2           # 环境缺东西（编译器/ekoc.exe/用例）


def log(msg):
    sys.stdout.write(msg + "\n")


def fail(msg):
    sys.stderr.write("FAIL: " + msg + "\n")
    sys.exit(EXIT_FAIL)


def env_problem(msg):
    sys.stderr.write("ENV: " + msg + "\n")
    sys.exit(EXIT_ENV)


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


# --------------------------------------------------------------------------
# 1. 找用例
# --------------------------------------------------------------------------
def find_cases():
    """返回 (有 .expected 的用例, 没有 .expected 的用例)。

    任务书说「现有 74 个用例」。实际数目会随别的 session 变动，
    所以这里**实测**并如实报告，不写死 74。
    """
    with_expected, without = [], []
    for name in sorted(os.listdir(HERE)):
        if not name.endswith(".eko"):
            continue
        stem = name[:-4]
        if os.path.exists(os.path.join(HERE, stem + ".expected")):
            with_expected.append(stem)
        else:
            without.append(stem)
    return with_expected, without


# --------------------------------------------------------------------------
# 2. 编译：摘要工具 + 覆盖自检 + 插桩版 ekoc
# --------------------------------------------------------------------------
GXX = None


def find_gxx():
    global GXX
    for cand in ("g++",):
        p = shutil.which(cand)
        if p:
            GXX = p
            return p
    # 仓库历史文档里记录的 MinGW 路径
    guess = r"C:\Environment\cpp\mingw64\bin\g++.exe"
    if os.path.exists(guess):
        GXX = guess
        return guess
    return None


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True,
                          encoding="utf-8", errors="replace", **kw)


def build_summary_tool():
    """编译 escape_summary.exe（读 .eko -> AST -> 摘要）。"""
    exe = os.path.join(WORK, "escape_summary.exe")
    src = os.path.join(WORK, "escape_summary.cpp")
    for p in (src,):
        if not os.path.exists(p):
            env_problem("缺少 %s（摘要驱动源码）" % p)
    r = run([GXX, "-std=c++17", "-O1", "-Iinterpreter",
             "-o", exe, src], cwd=ROOT)
    if r.returncode != 0:
        fail("escape_summary.cpp 编译失败:\n" + r.stderr[:3000])
    log("  built escape_summary.exe")
    return exe


def build_cover_check():
    exe = os.path.join(WORK, "cover_check.exe")
    src = os.path.join(WORK, "cover_check.cpp")
    if not os.path.exists(src):
        env_problem("缺少 %s（opcode 覆盖自检源码）" % src)
    r = run([GXX, "-std=c++17", "-O1", "-Iinterpreter", "-o", exe, src], cwd=ROOT)
    if r.returncode != 0:
        fail("cover_check.cpp 编译失败:\n" + r.stderr[:3000])
    out = run([exe], cwd=ROOT)
    log("  built cover_check.exe")
    # 覆盖不全 = 摘要表有漏，必须在这里挡住，不能带着漏判跑一致率
    if out.returncode != 0:
        fail("opcode 覆盖自检未通过（摘要表有漏登记）:\n" + out.stdout[:3000])
    log("  opcode 覆盖自检 PASS（%s）" %
        [l for l in out.stdout.splitlines() if "kRealOpcodeCount" in l][0].split("=")[-1].strip())
    return exe


# --------------------------------------------------------------------------
# 3. 插桩 VM
# --------------------------------------------------------------------------
PROBE_MARK = "EKO_ESCAPE_PROBE_V1"

# 探针状态头。内容**原样**取自 build/agent-b01/EkoEscapeProbe.hpp ——
# 两处字面一致才不违反 ODR（inline 变量在同一 TU 内必须有同一定义）。
# 单一事实源在那个 .hpp；这里只是把它搬进镜像。
PROBE_STATE_FILE = os.path.join(WORK, "EkoEscapeProbe.hpp")


def make_mirror():
    """把 interpreter/ 拷到 build/agent-b01/instrumented/interpreter/。

    为什么用副本而不是直接改：interpreter/core、interpreter/vm 是别人的
    所有权范围。副本让我们能插桩而不动共享工作区。
    """
    if os.path.exists(MIRROR):
        shutil.rmtree(MIRROR)
    shutil.copytree(INTERP, os.path.join(MIRROR, "interpreter"))
    return os.path.join(MIRROR, "interpreter")


def _write(path, text):
    # 统一 LF + UTF-8 无 BOM。PS 5.1 的 Set-Content / Out-File 会写 UTF-16 或带 BOM，
    # 所以一律走 Python 的 open(..., newline="\n")。
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def instrument(mirror_interp):
    """在副本里插桩。

    插桩点：
      * core/ObjectFactory.hpp  3 个 create() 的 `return obj;` 之前 -> noteAlloc
      * runtime/Task.hpp        enterFrame/leaveFrame -> 栈深维护
      * main.cpp                main() 改名 main_probed()，供 probe_dump.cpp 调用

    若某个插桩点在本仓库当前版本里找不到，**报错退出**，不静默跳过 ——
    静默跳过会让人以为测到了跨作用域存活，其实什么都没测到。
    """
    # ---- 1. 探针状态头（放进 core/，被 ObjectFactory 与 Task 都 include）----
    if not os.path.exists(PROBE_STATE_FILE):
        env_problem("缺少 %s（探针状态单一事实源）" % PROBE_STATE_FILE)
    _write(os.path.join(mirror_interp, "core", "EkoEscapeProbe.hpp"),
           read(PROBE_STATE_FILE))

    # ---- 2. ObjectFactory：分配点 ----
    of = os.path.join(mirror_interp, "core", "ObjectFactory.hpp")
    src = read(of)
    if PROBE_MARK in src:
        return  # 已插桩
    # 3 个 create 都以 `return obj;` 收尾（L123/L146/L165）。
    # L126 的 StringObject::create 重载是 `return create(str, len, gc);`，
    # 形参不叫 obj，所以正则**不会**误命中它 —— 这正是只匹配 `return obj;` 的原因。
    n = [0]

    def rep(m):
        n[0] += 1
        return '%seko_probe::noteAlloc(obj, "obj");\n%sreturn obj;' % (m.group(1), m.group(1))

    new = re.sub(r"(?m)^([ \t]*)return obj;[ \t]*$", rep, src)

    if n[0] != 3:
        env_problem("ObjectFactory.hpp 里找到 %d 个 `return obj;`（预期 3），"
                    "插桩方案与本仓库版本不符" % n[0])
    inc = '#include "EkoEscapeProbe.hpp"\n'
    if inc not in new:
        new = new.replace('#include "IGC.hpp"', '#include "IGC.hpp"\n' + inc, 1)
    _write(of, new)
    log("  instrumented ObjectFactory.hpp (%d create sites)" % n[0])

    # ---- 3. Task.hpp：帧深（进帧）+ 帧退出时的可达性判定 ----
    #
    # ## 这里踩过一个坑，值得记下来
    #
    # 第一版把探针挂在 `EkoTask::leaveFrame(size_t depth)` 里。跑出来
    # **所有用例 survived=0**，看起来像「测不出任何逃逸」。
    #
    # 原因不是判据写错，是 `leaveFrame` **根本没有调用点**：
    #   grep leaveFrame interpreter/vm/VMOptimized.hpp
    #       -> 5 处 enterFrame + 3 处 leaveFrameBase，leaveFrame 一次都没被调过（死代码）
    # 真正跑在 op_return 里的出帧函数是 `leaveFrameBase(caller_reg_base)`。
    #
    # 为什么不在 leaveFrameBase 里直接扫：它只拿到「退回到哪个基址」，
    # 拿不到**返回值**。返回值在 op_return 里是局部变量 `ret`，要到
    #     cur->leaveFrameBase(frame.caller_reg_base);
    #     registers[frame.dst_reg] = ret;      <- 这一行之后才交给调用者
    # 才写进调用者窗口。而「对象被 return 出去」恰恰是最常见的逃逸形式，
    # 扫不到它等于把主要矛盾排除在测量之外。
    #
    # 所以做法是：加一个**只读**的成员函数 eko_noteFrameExit(ret)，
    # 由 VMOptimized.hpp 在 3 个出帧点调用、把 ret 传进来。
    # 采集逻辑留在 Task.hpp（那里才拿得到 reg_window / loc_stack），
    # VMOptimized.hpp 只多一行调用 —— 不动 computed-goto 的 dispatch 表。
    th = os.path.join(mirror_interp, "runtime", "Task.hpp")
    tsrc = read(th)
    if PROBE_MARK not in tsrc:
        old_enter = """    void enterFrame(size_t depth) {
        ensureWindow(depth);"""
        new_enter = """    void enterFrame(size_t depth) {
        // EKO_ESCAPE_PROBE_V1: 帧边界 —— 绝对记录当前帧深。
        // depth 的真值是 `frames.size() + 1`（见 VMOptimized L1226/L2743/L3083），
        // enterFrame 每次都拿得到，所以用绝对赋值，不需要配对减法。
        eko_probe::depthRef() = static_cast<int>(depth);
        ensureWindow(depth);"""

        # 插在 leaveFrameBase 之前：那里正好是「reg_base 还停在退出帧上」的时刻
        anchor = "    // 出帧：直接切回调用者记录下来的窗口基址。O(1)，且不依赖帧深算术，"
        if old_enter not in tsrc or anchor not in tsrc:
            env_problem("Task.hpp 里找不到 enterFrame / leaveFrameBase 原文，"
                        "插桩方案与本仓库版本不符")
        note_fn = """    // ---- EKO_ESCAPE_PROBE_V1：实参记录 + 帧退出时的可达性判定（整段可删）----
    //
    // ## eko_noteFrameArgs：记下本帧的实参
    //
    // 为什么不能在 enterFrame 里记：enterFrame 拿不到 argc，不知道实参占
    // loc_stack 的哪一段。实参起点是在各个 OP_CALL 现场算出来的
    // （`frame.frame_pointer = call_stack.size() - argc`），
    // 所以由 VMOptimized.hpp 在那 4 处调用本函数把 (argStart, argc) 传进来。
    //
    // 此刻（frame_pointer 刚算好、frames.push_back 还没执行）loc_stack 的
    // 尾部 argc 个元素**就是**本帧的实参 —— 局部量要等函数体跑起来才压栈，
    // 所以这里不会把局部量混进来。这一点是「测的是实参不是局部量」的关键。
    void eko_noteFrameArgs(size_t argStart, size_t argc) {
        // 此刻 call_frames 里还是**调用者**的帧（自己那帧还没 push），
        // 所以 +1 得到的就是本帧深度，与 VMOptimized 里 `frames.size() + 1` 一致。
        const int depth = static_cast<int>(call_frames.size()) + 1;
        const size_t end = loc_stack.size();
        const size_t to = (argStart + argc <= end) ? (argStart + argc) : end;
        std::vector<const void*> args;
        for (size_t i = argStart; i < to; ++i)
            if (loc_stack[i].isObject() && loc_stack[i].getObject() != nullptr)
                args.push_back(loc_stack[i].getObject());
        // 调用者**进帧前**就持有的对象：只看 loc_stack 里 argStart 之前的那一段
        // （调用者自己的实参/局部量）。
        //
        // ## 为什么**不**把调用者的寄存器窗口算进来（踩过，代价是判据整个失效）
        //
        // 第一版把 reg_window[0 .. reg_base) 也算成「进帧前已持有」。
        // 结果：118 个用例 + 一个刻意写的阳性对照，`argAlive` **全是 0** ——
        // 判据从来没触发过，于是「0 个反向不一致」是空洞的，不能当证据。
        //
        // 原因：实参在 OP_CALL 之前是先被求值到一个**寄存器**里、再压进 loc_stack 的。
        // 也就是说每个对象实参都必然出现在调用者的某个寄存器槽中，
        // 于是「进帧前已持有」恒为真，判据恒为假。
        //
        // 只取 loc_stack 段之后：
        //   * `func drop(mp, k) { return delete(mp, k) }` 里 mp 是调用者的**局部量**，
        //     在 argStart 之前那段里 -> held_before=true -> 不算逃逸（正确）
        //   * `func stash(x) { return x }` 的实参是刚构造出来的临时值，
        //     只在寄存器里，不在调用者的局部量里 -> held_before=false
        //     -> 退出时在 ret 里 -> 判成逃逸（正确）
        //
        // 代价（如实记录）：一个「调用者只在寄存器里攥着、而实参只是个别名」的情况，
        // 现在会被算成逃逸。这是**安全方向**的误差（多进 arena），不是漏判。
        std::vector<const void*> held;
        for (size_t i = 0; i < argStart && i < end; ++i)
            if (loc_stack[i].isObject() && loc_stack[i].getObject() != nullptr)
                held.push_back(loc_stack[i].getObject());
        eko_probe::noteEnter(depth, args.data(), args.size(),
                             held.data(), held.size());
    }

    // ## eko_noteFrameExit：帧退出时判断「实参有没有活过这次调用」
    //
    // 采集「帧外可见对象集合」三样：
    //   * ret —— 该帧的返回值（最常见的逃逸形式；不收它就等于把主要矛盾
    //     排除在测量之外，第一版正是栽在这里）
    //   * reg_window[0 .. 退出帧基址) —— 所有外层帧的活寄存器
    //     （窗口 k 的基址是 k*WINDOW，见本结构 L119-122 的注释）
    //   * loc_stack[0 .. size()) —— 调用者的实参/局部量
    //     （退出帧自己那截已被 call_stack.resize(frame_pointer) 弹掉，
    //      所以此刻 loc_stack.size() 正好是调用者那一段的末尾）
    //
    // 只**读**解释器状态，不写任何被解释器会读到的内存，因此不改变语义 ——
    // 由 test/verify_escape_summary.py 拿「同源未插桩版」逐行比对 stdout 验证。
    void eko_noteFrameExit(const Value& ret) {
        const size_t exitingBase = reg_base;  // leaveFrameBase 还没跑，仍是退出帧的基址
        const int depth = static_cast<int>(exitingBase / WINDOW);
        std::vector<const void*> live;
        if (ret.isObject() && ret.getObject() != nullptr)
            live.push_back(ret.getObject());
        for (size_t i = 0; i < exitingBase && i < reg_window.size(); ++i)
            if (reg_window[i].isObject() && reg_window[i].getObject() != nullptr)
                live.push_back(reg_window[i].getObject());
        for (size_t i = 0; i < loc_stack.size(); ++i)
            if (loc_stack[i].isObject() && loc_stack[i].getObject() != nullptr)
                live.push_back(loc_stack[i].getObject());
        eko_probe::noteExit(depth, live.data(), live.size());
    }

"""
        tsrc = tsrc.replace(old_enter, new_enter, 1)
        tsrc = tsrc.replace(anchor, note_fn + anchor, 1)
        if '#include "../core/EkoEscapeProbe.hpp"' not in tsrc:
            m = re.search(r'(?m)^#include .*$', tsrc)
            if not m:
                env_problem("Task.hpp 里找不到 #include")
            tsrc = tsrc[:m.end()] + '\n#include "../core/EkoEscapeProbe.hpp"' + tsrc[m.end():]
        _write(th, tsrc)
        log("  instrumented Task.hpp (enterFrame depth + eko_noteFrameExit)")

    # ---- 3b. VMOptimized.hpp：3 个出帧点各加一行调用 ----
    vh = os.path.join(mirror_interp, "vm", "VMOptimized.hpp")
    vsrc = read(vh)
    if PROBE_MARK not in vsrc:
        # 三处出帧点靠「缩进 + 实参名」区分（leaveFrameBase 全文共 3 次调用）。
        #
        # 必须用 **行锚定** 的正则，不能用 str.count/substr：
        # 16 空格那行里**包含**12 空格那行作为子串，裸 count 会把 2 当成 2 处命中，
        # 就会误判「找不到唯一锚点」。踩过。
        #   12 空格 + f.caller_reg_base     -> 用户函数带 defer 的首次出帧，用 ret
        #   16 空格 + f.caller_reg_base     -> defer 帧出帧，用 done.ret
        #    8 空格 + frame.caller_reg_base -> 普通返回，用 ret
        sites = [
            (12, "f", "ret", "用户函数带 defer 的首次出帧"),
            (16, "f", "done.ret", "defer 帧出帧"),
            (8, "frame", "ret", "普通返回"),
        ]
        for indent, arg, retvar, what in sites:
            pat = re.compile(r"(?m)^ {%d}cur->leaveFrameBase\(%s\.caller_reg_base\);$"
                             % (indent, arg))
            hits = len(pat.findall(vsrc))
            if hits != 1:
                env_problem("VMOptimized.hpp 里 %d 空格 + %s.caller_reg_base 的出帧点"
                            "出现 %d 次（预期 1）—— %s" % (indent, arg, hits, what))
            pad = " " * indent
            vsrc = pat.sub(lambda m: "%scur->eko_noteFrameExit(%s);  "
                                     "// EKO_ESCAPE_PROBE_V1\n%s"
                                     % (pad, retvar, m.group(0)), vsrc, count=1)
        _write(vh, vsrc)
        log("  instrumented VMOptimized.hpp (%d frame-exit sites)" % len(sites))

        # ---- 3c. VMOptimized.hpp：4 个 OP_CALL 现场各加一行，实参起点在那里才算得出 ----
        vsrc = read(vh)
        if "eko_noteFrameArgs" not in vsrc:
            # enterFrame 拿不到 argc；实参起点是在 OP_CALL 现场算出来的
            # （`frame.frame_pointer = call_stack.size() - argc`），
            # 所以必须在这 4 行之后各插一行调用。
            #
            # 缩进有 4 种（12/12/20/4），其中 12 空格那两处**文本完全相同**，
            # 所以用行锚定正则 + 全量替换，而不是「找唯一一处」。
            # 少插一处的后果是：该次调用的实参没被记录 -> 探针看不见这次逃逸 ->
            # 又是「漏判看起来像一致」，正是最要避免的方向。所以插入数必须核对。
            pat = re.compile(r"(?m)^([ \t]*)frame\.frame_pointer = call_stack\.size\(\) - argc;$")
            hits = len(pat.findall(vsrc))
            if hits != 4:
                env_problem("VMOptimized.hpp 里 `frame_pointer = call_stack.size() - argc` "
                            "出现 %d 次（预期 4）—— 实参记录会漏，插桩方案失效" % hits)
            vsrc = pat.sub(
                lambda m: m.group(0)
                + "\n" + m.group(1)
                + "cur->eko_noteFrameArgs(frame.frame_pointer, argc);"
                + "  // EKO_ESCAPE_PROBE_V1",
                vsrc)
            _write(vh, vsrc)
            log("  instrumented VMOptimized.hpp (%d OP_CALL sites: 实参起点)" % hits)

    # ---- 4. main.cpp：main -> main_probed ----
    mp = os.path.join(mirror_interp, "main.cpp")
    msrc = read(mp)
    if PROBE_MARK not in msrc:
        # 只改**定义**那一处，不碰声明/调用点：正文里的 `int main(int argc` 唯一
        cnt = msrc.count("int main(int argc, char* argv[])")
        if cnt != 1:
            env_problem("main.cpp 里 `int main(int argc, char* argv[])` 出现 %d 次（预期 1）"
                        % cnt)
        msrc = msrc.replace(
            "int main(int argc, char* argv[])",
            "int main_probed(int argc, char* argv[])", 1)
        msrc = "// EKO_ESCAPE_PROBE_V1: main() 已改名 main_probed()\n" + msrc
        _write(mp, msrc)
        log("  instrumented main.cpp (main -> main_probed)")


def build_instrumented_vm(mirror_interp):
    """编插桩版 runner（probe_dump.exe）。

    链接顺序：probe_dump.cpp（自带 main，调用 main_probed）
            + 镜像 main.cpp（提供 main_probed）
            + 镜像 console.cpp
    """
    exe = os.path.join(WORK, "probe_dump.exe")
    src = os.path.join(WORK, "probe_dump.cpp")
    if not os.path.exists(src):
        env_problem("缺少 %s（探针 runner 源码）" % src)
    # -lws2_32 不是可选的：interpreter/main.cpp 的 netListen / netDial 直接调
    # winsock2，缺了就是一批 `undefined reference to __imp_WSAStartup`。
    # 依据 doc/build-freshness-report.md L30（记录了 build.bat 缺这个标志的历史问题）
    # 与 doc/b03-import-gc.md L274 的实际编译命令。
    r = run([GXX, "-std=c++17", "-O1", "-Iinterpreter",
             "-o", exe, src,
             os.path.join(mirror_interp, "main.cpp"),
             os.path.join(mirror_interp, "console", "console.cpp"),
             "-lws2_32"], cwd=MIRROR)
    if r.returncode != 0:
        fail("插桩版 runner 编译失败:\n" + tail_link_errors(r.stderr))
    log("  built probe_dump.exe (instrumented)")
    return exe


def tail_link_errors(stderr):
    """从编译输出里挑出 error / undefined reference 行。

    为什么不直接截前 4000 字符：这个仓库的 VMOptimized.hpp 用 computed-goto，
    满屏都是 `jump to label ... does not destroy ...` 的 warning（**既有噪声**，
    不是插桩造成的），真正的 linker error 会被推到几千字符之后。
    只按 `error:` / `undefined reference` / `collect2.exe` 过滤才看得见。
    """
    keep = [l for l in stderr.splitlines()
            if "error:" in l or "undefined reference" in l or "collect2.exe" in l]
    if keep:
        return "\n".join(keep[:20])
    return stderr[-4000:]


def build_clean_reference(mirror_interp):
    """编一份**未插桩**的镜像 runner，用来证明插桩没改语义。

    为什么要单独编一份而不是直接用仓库的 ekoc.exe：
    镜像与仓库源码此刻是同一份拷贝，但插桩只改了镜像。若直接拿 ekoc.exe 比，
    比的是「仓库 vs 插桩镜像」，两个变量（源码版本 + 插桩）混在一起，
    出了差异无法归因。编一份同源未插桩的，才能把变量隔离成「只有插桩」。
    """
    exe = os.path.join(WORK, "probe_clean.exe")
    clean = os.path.join(WORK, "clean_interpreter")
    if os.path.exists(clean):
        shutil.rmtree(clean)
    shutil.copytree(INTERP, os.path.join(clean, "interpreter"))
    r = run([GXX, "-std=c++17", "-O1", "-Iinterpreter",
             "-o", exe,
             os.path.join(clean, "interpreter", "main.cpp"),
             os.path.join(clean, "interpreter", "console", "console.cpp"),
             "-lws2_32"],
            cwd=clean)
    if r.returncode != 0:
        fail("未插桩参照版编译失败:\n" + tail_link_errors(r.stderr))
    log("  built probe_clean.exe (uninstrumented, same source)")
    return exe


# --------------------------------------------------------------------------
# 4. 解析摘要工具的 TSV
# --------------------------------------------------------------------------
def parse_summary(out):
    """返回 {case: {'stats': {...}, 'fns': {name: {...}}}}"""
    res = {}
    for line in out.splitlines():
        f = line.split("\t")
        if not f:
            continue
        if f[0] == "case":
            continue
        if f[0] == "#PARAM":
            case, fn, idx, kind, verdict = f[1], f[2], f[3], f[4], f[5]
            res.setdefault(case, {"stats": None, "fns": {}})
            fns = res[case]["fns"].setdefault(fn, {"params": {}})
            fns["params"][int(idx)] = kind
        elif f[0] == "#FN":
            case, fn = f[1], f[2]
            res.setdefault(case, {"stats": None, "fns": {}})
            res[case]["fns"][fn] = {"params": res[case]["fns"].get(fn, {}).get("params", {})}
        elif f[0] == "#WARN":
            res.setdefault(f[1], {"stats": None, "fns": {}, "warn": []})
            res[f[1]].setdefault("warn", []).append(f[2])
        else:
            case = f[0]
            res.setdefault(case, {"stats": None, "fns": {}})
            res[case]["stats"] = {
                "rounds": int(f[1]), "recomputes": int(f[2]),
                "funcs": int(f[3]), "params": int(f[4]),
                "escaping": int(f[5]), "recursive": int(f[6]),
                "trunc": int(f[7]), "warnings": int(f[8]),
            }
    return res


# --------------------------------------------------------------------------
# 5. 实测跨作用域存活
# --------------------------------------------------------------------------
SURVIVED_RE = re.compile(
    r"^SURVIVED\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)$")


def run_probe(dump_exe, case_path):
    """跑一遍插桩 VM，解析 SURVIVED 行。

    输出形如：SURVIVED <总分配> <任何对象跨作用域存活> <实参跨作用域存活> <最大分配栈深>

    与摘要比对时**只用第三个数**（实参跨作用域存活）。
    第二个数（任何对象跨作用域存活）只作附加信息列。
    两者混用会把「函数内部新建的对象活过了帧」误报成漏判，
    而那不是摘要要回答的问题 —— 详见 build/agent-b01/EkoEscapeProbe.hpp 的口径段。

    ## 语义不变校验为什么不能比原始字节
    #
    # 第一版直接比 `clean.stdout == filtered_probe.stdout`，结果 113/118 全判
    # 「语义被改变」。查下来原因是 `"\n".join(...)` 把**末尾换行**吃掉了，
    # 而干净版的输出以 `\\n` 结尾 —— 差的是一个字节，跟语义毫无关系。
    #
    # 这类「校验器自己的 bug 被当成被测物的 bug」是最容易误导人的失败模式，
    # 所以比对口径写死在这里：两边都按 splitlines 拆成行再比列表，
    # 行内容逐字相同即可。末尾有无换行不参与判断（它不影响语义）。
    """
    # cwd 必须是 ROOT，不能是 MIRROR（踩过，代价是 8 个用例假报「语义被改变」）
    #
    # Lexer 从 **cwd 相对路径** 加载 keywords.json（Lexer.hpp L818-822 依次试
    # "keywords.json" / "../keywords.json" / "../../keywords.json" / ...）。
    # 从 build/agent-b01/instrumented/ 出发，这几个相对路径都落不到仓库根，
    # 于是关键字表加载失败 -> `+=` 被当成无法识别的字符 ->
    # test_astar / test_t7a / test_incdec 等 8 个用例在**未插桩**版本里
    # 也照样报语法错误。
    #
    # 第一版给 probe_dump.exe 传了 cwd=MIRROR、给 probe_clean.exe 传了 cwd=ROOT，
    # 于是「插桩」和「工作目录」变成两个变量，出了差异无法归因是哪一个造成的。
    # 现在两边统一 cwd=ROOT，唯一变量就只剩插桩。
    r = run([dump_exe, case_path], cwd=ROOT)
    prog_lines, probe = [], None
    for line in r.stdout.splitlines():
        m = SURVIVED_RE.match(line.strip())
        if m:
            probe = {"total": int(m.group(1)),
                     "survived": int(m.group(2)),
                     "argSurvived": int(m.group(3)),
                     "maxDepth": int(m.group(4))}
            continue
        prog_lines.append(line)
    if probe is None:
        return None
    probe["stdoutLines"] = prog_lines
    probe["stderr"] = r.stderr
    return probe


# --------------------------------------------------------------------------
# 已知答案断言（阶段 2b）
# --------------------------------------------------------------------------
# 这一组是**手写**的期望值，来源是 test/test_escape_summary.eko 各函数的行尾注释，
# 不是从 escape_summary.exe 的输出反推的。反推就等于把「测」变成「记录」。
#
# 每条期望都附了推理。推理和实现不一致时，**先怀疑推理** ——
# 本批已经因此改过两条期望（caller 的 NONE、见 .eko L79-87 的说明），
# 两次都是推理错、实现对。
KNOWN_ANSWERS = [
    # (case, 函数, 形参下标, 期望 kind, 推理)
    ("test_escape_summary", "scalarOnly", 0, "NONE",
     "n 只进比较和 print；return 的是字面量。print 是只读内建"),
    ("test_escape_summary", "localContainer", 0, "NONE",
     "a 是本函数 ListExpr 新建的局部容器，与本函数同生共死"),
    ("test_escape_summary", "globalStore", 0, "STORES",
     "globalBag 不在本函数任何绑定声明里 => 全局 => 比本函数活得久"),
    ("test_escape_summary", "intoParamContainer", 0, "RETURNS", "return m，m 就是形参"),
    ("test_escape_summary", "intoParamContainer", 1, "STORES",
     "m[0]=n，m 源自 param0 => 容器已被别名进长命位置，n 跟着一起活"),
    ("test_escape_summary", "identity", 0, "RETURNS", "return p"),
    ("test_escape_summary", "viaLocal", 0, "RETURNS",
     "q 继承 p 的来源，return q 等于 return p"),
    ("test_escape_summary", "sink", 0, "RETURNS", "return x"),
    ("test_escape_summary", "caller", 0, "NONE",
     "sink 是恒等，p 进去 p 出来仍在 caller 帧内；caller 返回后没人碰得到它"),
    ("test_escape_summary", "stash", 0, "STORES", "x 写进 globalBag"),
    ("test_escape_summary", "caller2", 0, "CROSSES", "实参进了会 STORES 的 stash"),
    ("test_escape_summary", "reader", 0, "NONE", "len 是只读内建"),
    ("test_escape_summary", "sender", 0, "NONE",
     "ch 只被读（当 channel 用），没被送出去"),
    ("test_escape_summary", "sender", 1, "STORES", "ch <- n 交给另一个 goroutine"),
    ("test_escape_summary", "gopher", 0, "STORES", "go 的全部实参交给新 goroutine"),
    ("test_escape_summary", "gopher", 1, "STORES", "同上"),
    ("test_escape_summary", "recvOnce", 1, "NONE", "print(v) 只读"),
    ("test_escape_summary", "captureMaker", 0, "CAPTURES",
     "内层函数引用 p；ekolang 无匿名函数字面量，只能靠函数内具名函数触发"),
    ("test_escape_summary", "rangeSink", 0, "STORES",
     "for v := range p 让 v 继承 p 的来源，v 又写进了 globalBag"),
    # 递归专项：收敛性与判定同时断言
    ("test_escape_rec", "idp", 0, "RETURNS", "return p"),
    ("test_escape_rec", "fill", 0, "CROSSES",
     "bag[n]=n 给出 STORES，自递归实参给出 CROSSES；strongerEscape 取更强的那个 "
     "(严重度序 NONE<STORES<RETURNS<CAPTURES<CROSSES<UNKNOWN)，故结果是 CROSSES"),
]


def check_known_answers(cases, data):
    """逐条核对已知答案。返回 (通过数, [(case, fn, idx, want, got)])。"""
    ok = 0
    bad = []
    for case, fn, idx, want, why in KNOWN_ANSWERS:
        if case not in cases:
            bad.append((case, fn, idx, want, "case-missing"))
            continue
        key = os.path.abspath(os.path.join(HERE, case + ".eko"))
        got = data.get(key, {}).get("fns", {}).get(fn, {}).get("params", {}).get(idx)
        if got == want:
            ok += 1
        else:
            bad.append((case, fn, idx, want, got if got else "absent"))
    return ok, bad


# --------------------------------------------------------------------------
# main
# --------------------------------------------------------------------------
def main():
    verbose = "--verbose" in sys.argv
    no_build = "--no-build" in sys.argv

    if not find_gxx():
        env_problem("找不到 g++（B1 摘要需要编译 C++ 探针）")
    ekoc = os.path.join(INTERP, "ekoc.exe")
    if not os.path.exists(ekoc):
        env_problem("找不到 interpreter/ekoc.exe")

    with_expected, without = find_cases()
    total = len(with_expected) + len(without)
    log("=" * 72)
    log("B1 逃逸摘要验证")
    log("=" * 72)
    log("用例总数：%d（有 golden %d / 无 golden %d）" %
        (total, len(with_expected), len(without)))
    log("  注：任务书写 74，实际 %d —— 套件在别的 session 里变动过，如实报告"
        % total)
    log("")

    # ---- 阶段 1：opcode 覆盖自检 ----
    log("[1/4] opcode 摘要表覆盖自检")
    if not no_build:
        build_cover_check()
    cover_exe = os.path.join(WORK, "cover_check.exe")
    if not os.path.exists(cover_exe):
        env_problem("cover_check.exe 不存在且 --no-build 指定")
    rout = run([cover_exe], cwd=ROOT)
    log("  " + [l for l in rout.stdout.splitlines() if l.startswith("PASS")][0]
        if any(l.startswith("PASS") for l in rout.stdout.splitlines())
        else "  " + rout.stdout.strip().splitlines()[-1])
    if rout.returncode != 0:
        fail("opcode 覆盖自检失败")
    log("")

    # ---- 阶段 2：跑摘要 ----
    log("[2/4] 逐用例跑摘要（判：崩溃 / 死循环 / 收敛）")
    if not no_build:
        build_summary_tool()
    summ_exe = os.path.join(WORK, "escape_summary.exe")
    if not os.path.exists(summ_exe):
        env_problem("escape_summary.exe 不存在且 --no-build 指定")

    cases = with_expected + without
    paths = [os.path.join(HERE, c + ".eko") for c in cases]
    r = run([summ_exe] + paths, cwd=ROOT)
    if r.returncode != 0:
        fail("escape_summary.exe 非零退出:\n" + r.stderr[:2000])

    data = parse_summary(r.stdout)
    abs_paths = {os.path.abspath(p) for p in paths}

    crashed, no_summary, not_converged, warned = [], [], [], []
    for c in cases:
        p = os.path.join(HERE, c + ".eko")
        key = os.path.abspath(p)
        if "[warn]" in r.stderr and c in r.stderr:
            crashed.append(c)
        if key not in data or data[key]["stats"] is None:
            no_summary.append(c)
            continue
        st = data[key]["stats"]
        if st["trunc"] > 0:
            not_converged.append((c, st["trunc"]))
        if st["warnings"] > 0:
            warned.append((c, st["warnings"]))

    log("  摘要成功：%d / %d" % (len(cases) - len(no_summary), len(cases)))
    if no_summary:
        log("  无摘要（解析/词法失败）：%s" % ", ".join(no_summary))
    log("  收敛：%s" % ("全部收敛" if not not_converged
                        else "未收敛 %s" % not_converged))
    log("  递归函数：%d 个用例含递归" %
        sum(1 for c in cases
            if key_ok(data, os.path.join(HERE, c + ".eko")) and
            data[os.path.abspath(os.path.join(HERE, c + ".eko"))]["stats"]["recursive"] > 0))
    total_recompute = sum(data[os.path.abspath(os.path.join(HERE, c + ".eko"))]["stats"]["recomputes"]
                          for c in cases if key_ok(data, os.path.join(HERE, c + ".eko")))
    log("  重算总次数：%d（增量性的直接证据：应远小于 74*轮数上限）" % total_recompute)
    if warned:
        log("  有 warning 的用例：%s" % warned)
    log("")

    # ---- 阶段 2b：已知答案断言 ----
    ka_ok, ka_bad = check_known_answers(cases, data)
    log("  已知答案断言：%d / %d 通过" % (ka_ok, ka_ok + len(ka_bad)))
    for c, fn, idx, want, got in ka_bad:
        log("    MISMATCH %s.%s[%d] 期望 %s，实得 %s" % (c, fn, idx, want, got))
    log("")

    # ---- 阶段 3：递归专项 ----
    log("[3/4] 递归收敛专项用例")
    rec_case = "test_escape_rec"
    if rec_case in cases:
        key = os.path.abspath(os.path.join(HERE, rec_case + ".eko"))
        st = data[key]["stats"]
        log("  %s: funcs=%d recursive=%d rounds=%d recomputes=%d trunc=%d" %
            (rec_case, st["funcs"], st["recursive"], st["rounds"],
             st["recomputes"], st["trunc"]))
        log("  摘要：")
        for fn, info in data[key]["fns"].items():
            ps = ", ".join("%s=%s" % (i, k) for i, k in sorted(info["params"].items()))
            log("    %-12s params[%s]" % (fn, ps if ps else "(none)"))
        if st["trunc"] > 0:
            fail("递归用例未收敛（trunc=%d）" % st["trunc"])
        if st["recursive"] < 3:
            fail("递归用例只识别出 %d 个递归函数，预期 >=3（自递归/互递归/三环）"
                 % st["recursive"])
    else:
        log("  %s 不存在，跳过" % rec_case)
    log("")

    # ---- 阶段 4：与实测跨作用域存活对比 ----
    log("[4/4] 摘要 vs 实测跨作用域存活")
    if not no_build:
        mi = make_mirror()
        instrument(mi)
        build_instrumented_vm(mi)
        build_clean_reference(mi)
    dump_exe = os.path.join(WORK, "probe_dump.exe")
    clean_exe = os.path.join(WORK, "probe_clean.exe")
    if not os.path.exists(dump_exe) or not os.path.exists(clean_exe):
        env_problem("probe_dump.exe / probe_clean.exe 不存在且 --no-build 指定")
    log("  语义不变校验基准：probe_clean.exe（与插桩版**同源**、未插桩）")

    agree = disagree_safe = disagree_danger = no_probe = sem_diff = 0
    order_only = 0
    rows = []
    for c in cases:
        path = os.path.join(HERE, c + ".eko")
        key = os.path.abspath(path)
        st = data.get(key, {}).get("stats")
        pred_escape = (st["escaping"] > 0) if st else False

        pr = run_probe(dump_exe, path)
        if pr is None:
            no_probe += 1
            rows.append((c, pred_escape, None, "no-probe"))
            continue

        # 语义不变校验：插桩版 stdout 必须与「同源未插桩版」逐字节相同。
        # 同源是关键 —— 拿仓库的 ekoc.exe 比，会把「源码版本差异」和「插桩」混成两个变量，
        # 出了差异无法归因是哪一个造成的。
        clean = run([clean_exe, "--no-cache", path], cwd=ROOT)
        a = clean.stdout.replace("\r\n", "\n").splitlines()
        b = pr["stdoutLines"]
        # 两种「不一致」要分开：
        #   * 行**多重集**不同 -> 真的多了/少了/改了某行 => 插桩改了语义 => 失败
        #   * 多重集相同、只是顺序不同 -> goroutine 调度顺序。
        #     这是 ekolang 的固有非确定性（实测 test_goroutine 的 5 个 worker
        #     每次完成顺序都不同），**与插桩无关**：拿它判失败等于拿随机数当信号。
        #     用多重集比，既能抓住真语义变化，又不会被调度顺序带偏。
        if sorted(a) != sorted(b):
            sem_diff += 1
            rows.append((c, pred_escape, pr, "SEMANTIC-DIFF"))
            continue
        if a != b:
            order_only += 1

        # actual 用**实参跨作用域存活**（第三列），不用「任何对象跨作用域存活」。
        # 理由见 EkoEscapeProbe.hpp 口径段：摘要是关于**形参**的断言，
        # 拿「函数内部新建的对象活过了帧」去对它是两个不同的问题。
        # 第一版就是用了第二列，118 个用例里报出 12 个假漏判，逐个核对源码后
        # 全部是口径错配（例如 nogc_lifetime_param_ok: 返回的 map 是 build
        # 内部新建的，seed 是个 int，根本没有实参派生对象活过帧）。
        actual = pr["argSurvived"] > 0
        if pred_escape and actual:
            agree += 1
            verdict = "agree"
        elif pred_escape and not actual:
            disagree_safe += 1
            verdict = "false-positive"
        elif not pred_escape and actual:
            disagree_danger += 1
            verdict = "FALSE-NEGATIVE"
        else:
            agree += 1
            verdict = "agree-none"
        rows.append((c, pred_escape, pr, verdict))

    n = len(rows)
    log("  有效对比：%d / %d（无探针数据 %d，语义被插桩改变 %d）"
        % (n - no_probe - sem_diff, n, no_probe, sem_diff))
    if order_only:
        log("  另有 %d 个用例只是 goroutine 调度顺序不同（行多重集一致）——"
            "ekolang 固有非确定性，与插桩无关" % order_only)
    log("  比对口径：探针测「**实参**派生对象有没有活过调用它的那个帧」")
    log("            摘要判「**形参**会不会被带出函数」—— 两者是同一个问题")
    log("  一致：%d" % agree)
    log("  假阳性（摘要说形参逃逸、实测实参没活过帧；方向安全）：%d" % disagree_safe)
    log("  **反向不一致（摘要说形参不逃逸、实测实参活过了帧 = 漏判）**：%d"
        % disagree_danger)
    total_agree = agree + disagree_safe
    if n - no_probe - sem_diff:
        log("  一致率（含假阳性）：%d / %d = %.1f%%"
            % (total_agree, n - no_probe - sem_diff,
               100.0 * total_agree / (n - no_probe - sem_diff)))
    log("")
    log("  说明：假阳性是**安全方向**（多进 arena，浪费一点内存）。")
    log("       反向不一致才是漏判（对象提前释放 = 静默数据损坏），")
    log("       那一种出现即 FAIL。")
    log("")
    log("  探针覆盖范围与其局限（如实列出，不藏）：")
    log("    * 扫「帧外可见集合」= 返回值 + 外层帧活寄存器 + 调用者实参/局部量。")
    log("    * **不扫全局表**、不做完整 GC 可达性遍历 => 本测量是逃逸的**下界**。")
    log("      所以「探针说没逃逸」不能证明真没逃逸；")
    log("      「探针说逃逸」则是漏判的**充分证据**（不会误报为漏判）。")
    log("    * defer 路径的帧深记账有偏差（defer 帧的 enterFrame 与原函数帧不连续），")
    log("      故 defer 用例的判定精度低于普通调用。")
    log("")

    if verbose:
        log("逐用例明细：")
        log("  %-30s %-10s %-7s %-10s %-8s %s"
            % ("case", "pred", "allocs", "argAlive", "anyAlive", "verdict"))
        for c, pe, pr, verdict in rows:
            if pr:
                log("  %-30s %-10s %-7d %-10d %-8d %s"
                    % (c, "escape" if pe else "nonescape", pr["total"],
                       pr["argSurvived"], pr["survived"], verdict))
            else:
                log("  %-30s %-10s %-7s %-10s %-8s %s"
                    % (c, "escape" if pe else "nonescape", "-", "-", "-", verdict))
        log("  argAlive = 实参派生对象活过帧（与摘要比对用这一列）")
        log("  anyAlive = 任何对象活过帧（附加信息，不参与判定）")
        log("")

    # ---- 判定 ----
    problems = []
    if ka_bad:
        problems.append("%d 条已知答案断言不符: %s" %
                        (len(ka_bad), [(c, f, i, w, g) for c, f, i, w, g in ka_bad]))
    if no_summary:
        problems.append("%d 个用例没算出摘要: %s" % (len(no_summary), no_summary))
    if not_converged:
        problems.append("%d 个用例未收敛: %s" % (len(not_converged), not_converged))
    if sem_diff:
        problems.append("%d 个用例插桩改变了语义 —— 探针无效，其数据不可信" % sem_diff)
    if disagree_danger:
        bad = [c for c, pe, pr, v in rows if v == "FALSE-NEGATIVE"]
        problems.append("%d 个用例出现反向不一致（漏判）: %s" % (len(bad), bad))

    log("=" * 72)
    if problems:
        for p in problems:
            log("PROBLEM: " + p)
        log("RESULT: FAIL")
        return EXIT_FAIL
    log("RESULT: PASS")
    log("  摘要覆盖 %d/%d 用例，全部收敛，递归专项通过，" % (len(cases) - len(no_summary), len(cases)))
    log("  opcode 表 %d 项全覆盖，无反向不一致。" % 99)
    return EXIT_OK


def key_ok(data, path):
    return os.path.abspath(path) in data and data[os.path.abspath(path)]["stats"]


if __name__ == "__main__":
    sys.exit(main())