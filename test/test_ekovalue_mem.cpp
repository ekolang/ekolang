// test/test_ekovalue_mem.cpp -- EkoValue 字符串归属的单元测试
//
// 为什么要有这个文件：eko_runtime.h 把短串内联、长串上堆并引用计数，而
// EkoValue 因此**不再是 trivially copyable**（它有了析构函数）。这条性质一旦
// 破掉，症状是跑几百万步之后才崩、或者悄悄变成无界泄漏 —— print 型的 .eko
// 黄金测试两种都抓不到。
//
// 这个文件只管**归属正确性**：计数怎么加减、共享还是深拷贝、赋值会不会把
// 别人悬空、移动后源会不会被二次释放、realloc 搬迁后内容还对不对。
// 「到底漏没漏」不在这儿测 —— 那要看进程 RSS，由
// `python test/bench_ekovalue.py --rss` 端到端量（探针 probe_speed_str12）。
// 曾经试过在这里覆盖全局 operator new/delete 计数，但 MinGW 上 std::string
// 的内部缓冲**不走**被替换的 operator new、**走**被替换的 operator delete，
// 净计数永远对不平（每建一个堆串净 -1），仪器本身是坏的，不如不要。
//
// 跑法：python test/bench_ekovalue.py --selftest

#include "../interpreter/backends/eko_runtime.h"

#include <cstdio>
#include <atomic>
#include <string>
#include <thread>
#include <utility>
#include <vector>

static int g_failures = 0;
static int g_checks = 0;
static int g_caseStart = 0;

static void report(const char* name) {
    const int bad = g_failures - g_caseStart;
    std::printf(" %-40s %s\n", name, bad ? "FAIL" : "ok");
    g_caseStart = g_failures;
}

#define CHECK(cond)                                                        \
    do {                                                                   \
        ++g_checks;                                                        \
        if (!(cond)) {                                                     \
            ++g_failures;                                                  \
            std::printf("\n  FAIL %s:%d  %s", __FILE__, __LINE__, #cond);  \
        }                                                                  \
    } while (0)

// ── 用例 ──────────────────────────────────────────────────────────────

static void case_size_and_tags() {
    using V = EkoValue;
    static_assert(sizeof(V) == 16, "EkoValue 必须是 16 字节");
    CHECK(V::nil_().tag == V::T::NIL);
    CHECK(V::integer(-3).isInt() && V::integer(-3).asInt() == -3);
    CHECK(V::number(2.5).tag == V::T::NUM && V::number(2.5).asNum() == 2.5);
    CHECK(V::number(2.0).tag == V::T::NUM);        // 整数值的 double 仍是 NUM
    CHECK(V::boolean_(true).asBool() && !V::boolean_(false).asBool());
    CHECK(!V::integer(0).isTrue());
    CHECK(!V::number(0.0).isTrue());

    // 非数值的 asNum()/asInt() 必须显式给 0。union 里那个位置装的是别的位模式，
    // 图省事写 `tag==INT ? (double)i : d` 会读出垃圾浮点数。
    CHECK(V::boolean_(true).asNum() == 0.0);
    CHECK(V::boolean_(true).asInt() == 0);
    CHECK(V::nil_().asNum() == 0.0);
    CHECK(V::nil_().asInt() == 0);
    CHECK(V::string_("x").asNum() == 0.0);
    CHECK(V::string_("x").asInt() == 0);

    // 超过 2^53 的整数不经 double 中转
    const long long big = 9007199254740993LL;
    CHECK(V::integer(big).asInt() == big);

    // 注意 asStr() / heapStr() 只在 tag==STR 时有效。对 INT 调 asStr() 会去读
    // payload 的低字节当指针解引用 —— 和 union 那条纪律一样，属于调用方的错，
    // 所以这里只钉住「isStr() 判定有效」，不去测非 STR 上的 asStr()。
    CHECK(!V::integer(0).isStr());
    CHECK(!V::nil_().isStr());
}

static void case_string_inline_vs_heap() {
    using V = EkoValue;
    // 边界：7 字节内联，8 字节上堆
    CHECK(std::string(7, 'a').size() == V::INLINE_STR_MAX);
    CHECK(std::string(8, 'a').size() == V::INLINE_STR_MAX + 1);

    for (size_t n = 0; n <= 20; ++n) {
        const std::string s(n, 'z');
        V v = V::string_(s);
        CHECK(v.isStr());
        CHECK(v.asStr().size() == n);
        CHECK(std::string(v.asStr()) == s);
        if (n <= V::INLINE_STR_MAX) CHECK(v.heapStr() == nullptr);
        else                        CHECK(v.heapStr() != nullptr);
    }
    // UTF-8 按字节数而不是字符数算
    const std::string zh = "\xe4\xbd\xa0\xe5\xa5\xbd";   // 6 字节 / 3 字符
    CHECK(zh.size() == 6);
    CHECK(std::string(V::string_(zh).asStr()) == zh);
    // 空串是「内联的 0 长串」，且必须是真值（对齐 VM：字符串是 OBJECT 恒真）
    V empty = V::string_("");
    CHECK(empty.isStr() && empty.asStr().empty() && empty.isTrue());
}

static void case_copy_shares_and_counts() {
    using V = EkoValue;
    const std::string s = "a string longer than seven bytes";
    V a = V::string_(s);
    CHECK(a.heapStr() != nullptr);
    CHECK(a.heapStr()->rc == 1);

    V b = a;                                    // 拷贝构造
    CHECK(b.heapStr() == a.heapStr());          // 共享同一份，不是深拷贝
    CHECK(a.heapStr()->rc == 2);
    CHECK(std::string(b.asStr()) == s);

    std::vector<V> v;
    v.push_back(b);                             // 拷贝进容器
    CHECK(a.heapStr()->rc == 3);
    v.clear();
    CHECK(a.heapStr()->rc == 2);                // 容器销毁后计数回落

    V c;
    c = a;                                      // 拷贝赋值
    CHECK(a.heapStr()->rc == 3);
    c = V::integer(7);                          // 赋成非字符串 → 释放
    CHECK(c.isInt() && a.heapStr()->rc == 2);
}

static void case_aliasing_assign_does_not_dangle() {
    using V = EkoValue;
    const std::string s1 = "first string long enough to be heap allocated";
    const std::string s2 = "second string also long enough to go on the heap";

    // 场景：两个元素共享同一个串，然后其中一个被覆写。
    // operator= 若先 release 再 retain，会把另一个元素悬空 —— 所以顺序反了
    // 这里读到的是已释放内存，ASan 之外往往只表现为「偶尔打印出乱码」。
    std::vector<V> items;
    items.push_back(V::string_(s1));
    items.push_back(items[0]);                  // 共享，rc = 2
    CHECK(items[0].heapStr() == items[1].heapStr());
    CHECK(items[0].heapStr()->rc == 2);

    items[0] = V::string_(s2);
    CHECK(items[0].heapStr() != items[1].heapStr());
    CHECK(std::string(items[0].asStr()) == s2);
    CHECK(std::string(items[1].asStr()) == s1);  // 关键：不能被误删
    CHECK(items[1].heapStr()->rc == 1);

    // 自赋值必须是 no-op
    items[1] = items[1];
    CHECK(std::string(items[1].asStr()) == s1);
    CHECK(items[1].heapStr()->rc == 1);

    // 两个元素之间赋值，源在被覆写之后仍然有效
    items[0] = items[1];
    CHECK(items[0].heapStr() == items[1].heapStr());
    CHECK(std::string(items[0].asStr()) == s1);
}

static void case_move_neutralises_source() {
    using V = EkoValue;
    const std::string s = "a string long enough to require a heap allocation";
    V a = V::string_(s);
    EkoStr* raw = a.heapStr();
    CHECK(raw->rc == 1);

    V b = V(std::move(a));
    CHECK(b.heapStr() == raw);
    CHECK(a.tag == V::T::NIL);                  // 源被置空，不会再减一次
    CHECK(raw->rc == 1);                        // 移动不是拷贝，计数不该 +1

    V c = V::nil_();
    c = V(std::move(b));
    CHECK(c.heapStr() == raw);
    CHECK(b.tag == V::T::NIL);
    CHECK(std::string(c.asStr()) == s);
}

static void case_container_realloc_keeps_strings_valid() {
    using V = EkoValue;
    const std::string s = "payload that must survive a vector reallocation";
    V shared = V::string_(s);

    std::vector<V> v;
    v.push_back(shared);
    for (int i = 0; i < 64; ++i) v.push_back(V::integer(i));   // 逼多次 realloc
    for (int i = 0; i < 64; ++i) v.push_back(shared);          // 65 个共享者

    CHECK(std::string(v[0].asStr()) == s);
    CHECK(v[0].heapStr() == v[65].heapStr());
    CHECK(v[0].heapStr() == v[128].heapStr());
    CHECK(v[0].heapStr()->rc == 66);
    CHECK(v[64].isInt() && v[64].asInt() == 63);
}

static void case_concurrent_capture_of_one_string() {
    // 钉住 rc 必须是原子的。
    //
    // 生成的 `go` / `defer` 用 `[=]` 捕获实参（NativeBackend.hpp 的 GoStmt /
    // DeferStmt），捕获就是拷 EkoValue。于是
    //     var s = "一个超过七字节的串"
    //     go f(s); go f(s)
    // 会让两个 worker 线程各持一份、各 `++rc`。rc 是普通 long long 时这就是
    // 并发写丢更新：计数偏小，之后两次 release 都看到 1，`delete` 跑两遍。
    //
    // 这个用例不指望「一定崩」—— 丢更新是概率事件。可断言的是：
    //   (a) 拷贝出来的每一份内容都完好（rc 被并发写坏时值本身不会坏，所以这条
    //       主要是排除「读到了已释放内存」）；
    //   (b) 2N 份拷贝同时存活时 rc 恰好是 2N+1，一次更新都没丢；
    //   (c) 全部释放后 rc 精确回到 1，原始持有者仍能读到内容 —— 若中途有并发
    //       release 把计数压到 0，EkoStr 就被 delete 了，这一步会读到已释放内存
    //       （非原子版本在这里表现为崩溃或乱码）。
    const int N = 20000;
    const std::string s = "a string long enough to be heap allocated, shared by threads";
    EkoValue shared = EkoValue::string_(s);
    EkoStr* raw = shared.heapStr();
    CHECK(raw != nullptr);

    std::atomic<long long> torn{0};
    std::vector<std::vector<EkoValue>> held(2);
    std::vector<std::thread> ts;
    for (int t = 0; t < 2; ++t) {
        held[t].reserve(N);
        ts.emplace_back([&, t] {
            for (int k = 0; k < N; ++k) {
                held[t].push_back(shared);      // 拷贝 = fetch_add
                if (std::string(held[t].back().asStr()) != s) torn.fetch_add(1);
            }
        });
    }
    for (auto& t : ts) t.join();

    CHECK(torn.load() == 0);                     // 没读到过坏内容
    CHECK(raw->rc.load() == 2LL * N + 1);        // 一次更新都没丢
    CHECK(std::string(shared.asStr()) == s);     // 原串仍然完好

    held.clear();                                // 2N 份拷贝同时消失
    CHECK(raw->rc.load() == 1);                  // 精确回到 1，没多减也没少减
    CHECK(std::string(shared.asStr()) == s);     // 仍然可读 = 没被提前 delete
}

static void case_dtor_ignores_vec_and_map() {
    // 析构函数只管字符串。VEC / MAP 的 p 指向 EkoVec / EkoMap，本运行时**刻意
    // 不回收**容器（没有所有权语义）。所以最后一个 vec 值析构掉时，绝不能顺手
    // 把 EkoVec 也 delete —— 那会让所有逃逸的容器引用变成悬空指针。
    // 用分配计数验证不了这件事（不 delete 才是对的），所以改成：值析构之后
    // 仍能通过它持有的指针读到内容。
    struct Probe : EkoVec { int n = 42; };
    Probe* pv = new Probe();
    {
        EkoValue v = EkoValue::vec(pv);
        CHECK(v.isVec() && v.vecp() == pv);
    }                                   // v 在这里析构
    CHECK(pv->n == 42);                 // 没被误删
    delete pv;                          // 这个 delete 由本测试自己负责
}

// ── 主流程 ────────────────────────────────────────────────────────────

int main() {
    std::printf("test_ekovalue_mem: EkoValue string ownership\n");

    case_size_and_tags();              report("size / tags / asNum on non-numerics");
    case_string_inline_vs_heap();      report("inline vs heap boundary");
    case_copy_shares_and_counts();     report("copy shares, counts up and down");
    case_aliasing_assign_does_not_dangle(); report("aliasing assign must not dangle");
    case_move_neutralises_source();    report("move neutralises the source");
    case_container_realloc_keeps_strings_valid(); report("vector realloc keeps strings");
    case_dtor_ignores_vec_and_map();   report("dtor ignores vec/map payloads");
    case_concurrent_capture_of_one_string(); report("concurrent capture, atomic rc");

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
