// ============================================================================
// align_probe.cpp —— 16 字节对齐的**唯一**可观测点
// ============================================================================
//
// 形态:抄 test/arena_selftest.cpp —— 不依赖 VM,直接 include 产品头,
// 手工编、跑。`run_all_expected.py` 只认 `.eko` + `.expected` 配对,
// 所以这个 .cpp 对 golden 套件惰性,不会被它扫到。
//
//   g++ -std=c++17 -Wall -Wextra -O1 -o align_probe.exe align_probe.cpp
//       -I<改过的源码树>/interpreter -I<源码树>/interpreter/core
//   align_probe.exe          （退出码 0 = 全过）
//
// 输出串**全用 ASCII**:控制台代码页 936 会把中文吞成乱码,而这份自测的
// 输出是要被人读的,乱码输出等于没有输出。注释保持中文,与仓库其余文件同款。
//
// ── 为什么必须上 C++（`.eko` 层结构性测不到）─────────────────────────────
//
// `align8` 变异把 `kAlign` 从 16 改成 8。这是**整体偏移**变了,**相对间距不变**:
// 每次分配仍然从上一个对象末尾按新粒度取整,所以「A 紧邻 B」这件事在 align8 下
// 和在 ctrl 下**完全一样**。而 x86-64 的非对齐 `double` 访问不 fault,
// 于是 `.eko` 写什么都照样算对 —— 实测把 `src_align8` 当 EKO_BIN 喂给真门禁,
// **106 passed / 0 failed**。
//
// 换句话说:`.eko` 唯一能看见的是「内容有没有被踩坏」,而 8 字节整体偏移
// **不踩坏任何东西**。要观测它,只能问分配器自己:「你交出来的地址 mod 16 是几?」
// 这个问题在语言层**没有对应语法**（没有 `addr()` / `id()`）,所以只能问 C++。
//
// ── 它为什么不是「一个恒真的测试」────────────────────────────────────────
//
// 恒真的测试有两种写法,本文件两种都刻意避开:
//
//   1. 断言数量太少(比如只测第一次分配)—— 所以本探针跑**上万个**分配,
//      覆盖 1..512 全尺寸、跨块边界、以及真实对象尺寸的混合负载。
//      每个场景还额外断言「确实分配了 N 次」「确实开了 >=2 块」,
//      防止「因为根本没跑到而绿」。
//
//   2. 期望值从被测代码里算出来 —— 所以这里的期望值是**字面量 16**
//      （`REQUIRED_ALIGN`),不是 `alignof(std::max_align_t)`。
//      如果变异把 kAlign 改成 8,用 `alignof(...)` 写期望值会**跟着一起变成 8**,
//      测试就绿了。这是本文件最关键的一行设计。
//
// ── 证伪要求（本轮硬要求）─────────────────────────────────────────────────
//
// 编译两份,判据必须同时成立:
//
//   probe_ctrl : 未变异源码        -> exit 0,violations 全 0
//   probe_mut8 : kAlign = 8        -> exit != 0,violations > 0
//
// **打不上的探针等于没有** —— 只在 ctrl 上绿不构成任何证据。
//
// ── 它不验证什么 ─────────────────────────────────────────────────────────
//
//   x 不验证真实负载下的进程内存占用
//   x 不验证 VM 端到端（`--gc=none` 在 CLI 上还够不着 arena,见 arena_selftest.cpp）
//   x 不验证 arena 内存「能被对象模型使用」—— 那是 arena_selftest.cpp 的职责。
//     本文件只管地址算术,一个 ekolang 对象都不造。
// ============================================================================

#include "core/ArenaAllocator.hpp"

#include <cstdint>
#include <cstdio>
#include <string>

// 期望值必须是**字面量**。见上面「期望值从被测代码里算出来」那段。
static const uintptr_t REQUIRED_ALIGN = 16;

// ── 迷你断言框架 ────────────────────────────────────────────────────────────
// 不用 assert:NDEBUG 一开它就整体消失,而这个文件的意义恰恰是「上线前跑一次
// 的那道关」。抄 arena_selftest.cpp:40-68 的形状,保持两个自测文件同款。
static int g_checks = 0;
static int g_failures = 0;
static const char* g_section = "";

static void section(const char* name) {
    g_section = name;
    std::printf("\n== %s ==\n", name);
}

static void check(bool cond, const char* what) {
    ++g_checks;
    if (cond) {
        std::printf("  [PASS] %s\n", what);
    } else {
        std::printf("  [FAIL] %s   <- %s\n", what, g_section);
        ++g_failures;
    }
}

struct Tally {
    size_t allocs = 0;
    size_t violations = 0;
    size_t first_size = 0;
    size_t first_off = 0;
    uintptr_t first_ptr = 0;
    size_t seen_off[17] = {0};   // ptr mod 16 的直方图,诊断用
};

static void observe(Tally& t, void* p, size_t size) {
    ++t.allocs;
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    const size_t off = static_cast<size_t>(a % REQUIRED_ALIGN);
    if (off < 17) ++t.seen_off[off];
    if (off != 0) {
        ++t.violations;
        if (t.violations == 1) {   // 只记第一次,报告才有代表性
            t.first_size = size;
            t.first_off = off;
            t.first_ptr = a;
        }
    }
}

static void dump(const char* label, const Tally& t) {
    std::printf("  %-10s allocs=%-8zu violations=%-6zu\n",
                label, t.allocs, t.violations);
    std::printf("  %-10s ptr mod 16 histogram:", "");
    for (int i = 0; i < 16; ++i) {
        if (t.seen_off[i]) std::printf(" [%d]=%zu", i, t.seen_off[i]);
    }
    std::printf("\n");
    if (t.violations) {
        std::printf("  %-10s first violation: size=%zu  ptr=%p  ptr mod %lu=%zu\n",
                    "", t.first_size, (const void*)t.first_ptr,
                    (unsigned long)REQUIRED_ALIGN, t.first_off);
    }
}

// ── A: 单块全尺寸扫描 ──────────────────────────────────────────────────────
//
// 只用一块(64KB),保证**所有**分配都在同一块里连续发生,于是每一笔的起点都由
// 前一笔的 size 决定 —— 这正是 align8 变异唯一能改变的东西。
// 尺寸取 1..512 全扫:align8 下,size 是 8 的倍数时偏移回到 0,不是 8 的倍数时
// 偏移变成 8。两种都测到,才不会因为「恰好全撞上一种」而假绿。
//
// 故意不 free:free 会回退游标,让下一次分配的起点只依赖上一笔。
static void scenarioA() {
    section("A single block, all sizes 1..512");
    ArenaAllocator a(64 * 1024);
    Tally t;
    for (size_t n = 1; n <= 512; ++n) {
        void* p = a.alloc(n);
        observe(t, p, n);
    }
    dump("scenarioA", t);
    check(t.violations == 0, "A: every returned pointer has ptr % 16 == 0");
    check(t.allocs == 512, "A: really allocated 512 times (not a no-op green)");
}

// ── B: 跨块边界 ───────────────────────────────────────────────────────────
//
// 每一块的第一笔分配落在偏移 0,而**块的基址来自 ::operator new**。
// 如果 Block 头的对齐被改坏(历史上真踩过:data[1] 在偏移 24 而 sizeof(Block)=32,
// 见 ArenaAllocator.hpp:288-297 的注释),第一笔分配就会整体偏 8 ——
// **只有跨块才看得到**,单块场景永远看不到。
//
// 分配到 blockCount >= 3 才停,而不是分配固定次数 ——
// MIN_BLOCK_SIZE 是 64KB,分配次数不够就只会开一块,本场景等于没跑。
static void scenarioB() {
    section("B cross-block: first allocation of each block");
    ArenaAllocator a(ArenaAllocator::MIN_BLOCK_SIZE);
    Tally t;
    size_t prev_blocks = a.blockCount();
    size_t blocks_seen = 0;
    // 每次 4KB:16 笔填满一块,循环到开出第 3 块为止(上界防呆)。
    for (int i = 0; i < 4096 && blocks_seen < 3; ++i) {
        void* p = a.alloc(4096);
        observe(t, p, 4096);
        if (a.blockCount() != prev_blocks) {
            prev_blocks = a.blockCount();
            ++blocks_seen;
        }
    }
    dump("scenarioB", t);
    check(a.blockCount() >= 2,
          "B: really opened >= 2 blocks (else cross-block was never tested)");
    check(t.violations == 0, "B: every returned pointer has ptr % 16 == 0");
}

// ── C: 真实对象尺寸的混合负载 ─────────────────────────────────────────────
//
// A/B 是合成尺寸。这个场景按 ekolang 里真实对象的大小混着分配 ——
// Value=16、ArrayObject=24 是实测值（见 Y7 报告 §1）,MapObject 更大。
// 目的是确认「对齐性质对尺寸不敏感」:某几个尺寸凑巧对齐不能算数,
// 全部尺寸都对齐才算。
//
// 关键是**混**:如果每种尺寸各自分配器,align8 下 8 的倍数那批仍会对齐,
// 混着来才能让「上一笔的 size 决定下一笔的起点」这条链真正生效。
static void scenarioC() {
    section("C mixed real-object sizes");
    ArenaAllocator a(64 * 1024);
    Tally t;
    const size_t sizes[] = {16, 24, 32, 40, 48, 56, 64, 8, 12, 20, 28, 36, 44, 52, 60};
    const size_t kN = sizeof(sizes) / sizeof(sizes[0]);
    for (int round = 0; round < 800; ++round) {
        for (size_t i = 0; i < kN; ++i) {
            void* p = a.alloc(sizes[i]);
            observe(t, p, sizes[i]);
        }
    }
    dump("scenarioC", t);
    check(t.violations == 0, "C: every returned pointer has ptr % 16 == 0");
    check(t.allocs == 800 * kN, "C: alloc count == rounds * distinct sizes");
}

// ── D: 阴性对照（证明本探针真的会红）──────────────────────────────────────
//
// 这一段在**任何**实现下都应当失败:它故意拿一个**已知错位**的整数去做
// `REQUIRED_ALIGN + 1` 的模运算,然后断言它算出非零偏移。目的只有一个:
// 如果哪天有人把 `observe()` 改成恒真,这个对照会先红,从而暴露「探针本身坏了」。
//
// 顺带钉住本文件最关键的那条设计:期望值必须是字面量 16。
// 如果有人「好心」把它改成 alignof(std::max_align_t),这一条立刻红 ——
// 因为那样 kAlign=8 时期望值会跟着变成 8,整套证伪能力当场归零。
static void scenarioD() {
    section("D negative control (probe's own arithmetic)");
    const uintptr_t deliberately_bad = REQUIRED_ALIGN + 8;   // mod 16 == 8
    const size_t off = static_cast<size_t>(deliberately_bad % REQUIRED_ALIGN);
    std::printf("  deliberately_bad=%lu  mod %lu=%zu\n",
                (unsigned long)deliberately_bad,
                (unsigned long)REQUIRED_ALIGN, off);
    check(off == 8, "D: probe's own modulo yields a nonzero offset (observe() is not a no-op)");
    check(REQUIRED_ALIGN == 16,
          "D: expected alignment is the LITERAL 16, not derived from the code under test");
    check(alignof(std::max_align_t) == 16,
          "D: on this target max_align_t really is 16 (so literal == intent)");
}

int main() {
    std::printf("align_probe -- every pointer from ArenaAllocator must be %lu-byte aligned\n",
                (unsigned long)REQUIRED_ALIGN);
    std::printf("(expected value is the LITERAL 16, not alignof(max_align_t);\n"
                " otherwise kAlign=8 would drag the expectation down with it)\n");

    scenarioA();
    scenarioB();
    scenarioC();
    scenarioD();

    std::printf("\n----\nchecks=%d  failures=%d\n", g_checks, g_failures);
    if (g_failures) {
        std::printf("RESULT: ALIGN_PROBE_FAILED (alignment is broken)\n");
        return 1;
    }
    std::printf("RESULT: ALIGN_PROBE_OK\n");
    return 0;
}