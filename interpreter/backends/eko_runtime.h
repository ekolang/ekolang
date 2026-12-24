#pragma once
// eko 原生后端运行时（路线 A：AOT → C++ Transpiler）
// 提供一个与 VM 语义对齐的轻量值类型 EkoValue，以及算术 / 比较 / 逻辑 /
// 打印等内建函数。生成的 C++ 代码只包含本头，运行时不依赖 eko VM。
#include <string>
#include <string_view>
#include <cmath>
#include <vector>
#include <list>
#include <cstdint>
#include <utility>
#include <chrono>
#include <deque>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <atomic>
#include <stdexcept>
#include <unordered_map>
// 标准库内建（正则 / JSON）用：见下方 eko_stdlib_native 段的说明。
#include <regex>
#include <algorithm>
#include <cstdio>
#include <cerrno>
#include <cstdlib>
// H5 字符串库 / H10 / M11 / M10 用（见 stdlib native 段之后那一批）。
#include <random>       // eko_rand 的 mt19937 引擎
#include <unordered_set>  // eko_deep_copy 的环检测路径集合
#include <ctime>        // eko_now 的 Unix 秒

// ── 无异常 / 无线程构建（由 NativeBackend 按程序是否用到 try / go 决定）──
//
// 生成的 main 里那句 try/catch 本身就强制链接 libstdc++ + libgcc，而
// `std::recursive_mutex` / `EkoScheduler` 又把 libwinpthread 拉进来；实测
// 这几样让进程启动多 ~1.4ms。对 `fib(30)` 这种总时长 ~7ms 的程序，启动税
// 比计算本身还大，直接导致「比纯 C 慢」。
//
// 程序里**没有** eko 的 `try` 语句时，运行期的致命错误不需要被 catch：
// 直接打 stderr 再 exit(1)，与 catch 分支打印 what() 逐字节一致。
// 程序里**没有** `go` 时，print 锁与调度器整个不引用。
// 当前语句的源位置。由 NativeBackend 在「可能抛错」的语句前写入，
// 运行期错误打印时用它把 `[0:0]` 变成真实位置。
inline int& eko_cur_line() {
    static int v = 0;
    return v;
}
inline int& eko_cur_col() {
    static int v = 0;
    return v;
}

#if defined(EKO_NO_EXCEPTIONS)
[[noreturn]] inline void eko_fatal(const std::string& msg) {
    std::fflush(stdout);
    std::fprintf(stderr, "错误 [%d:%d]: ", eko_cur_line(), eko_cur_col());
    std::fputs(msg.data(), stderr);
    std::fputc('\n', stderr);
    std::exit(1);
}
#define EKO_THROW_RUNTIME(msg) ::eko_fatal(msg)
#else
#define EKO_THROW_RUNTIME(msg) throw ::std::runtime_error(msg)
#endif

// 容器类型（数组 / 字典）；native 侧以堆对象持有，对齐 VM 的 LIST/DICTIONARY。
struct EkoVec;
struct EkoMap;
struct EkoChan;   // channel（对齐 VM 的 ChannelObject）

// 堆上的字符串。引用计数**放在分配对象内部**而不是 EkoValue 里 —— payload
// 只有 8 字节，装不下「指针 + 计数」两个词；计数与对象同生共死，也少一次
// 间接寻址。
//
// 不可变是前提：eko_runtime.h 里没有任何一处原地改写字符串内容，所以拷贝
// 只需加计数，不必深拷贝。
//
// **rc 必须是原子的。** 这不是「保险起见」：生成的 `go` / `defer` 用 `[=]` 捕获
// 实参（NativeBackend.hpp 的 GoStmt / DeferStmt），捕获动作就是拷贝 EkoValue。
// `var s = "一个超过七字节的串"; go f(s); go f(s)` —— 两个 task 各自持一份，
// 各自 `++rc`，这就是两个 worker 线程上的**并发写**。非原子的 `++` 丢一次更新，
// 计数会偏小，后面 release 就会重复 delete。
//
// 代价：原子加在 x86 上是 `lock xadd`，约 20 周期。但它只出现在**长串**路径上，
// ≤7 字节内联串的 retain/release 立刻被 `heapStr()` 的判空挡掉，数值路径根本不碰。
// 所以数值探针的加速不受影响，probe_speed_str12 会变慢一点（跑脚本看实际数字）。
struct EkoStr {
    std::atomic<long long> rc;
    std::string            s;
};

// M1 / G1：EkoFunc 的前向声明。
//
// EkoValue 里有 `static EkoValue func_(EkoFunc*)` 与 `isFunc()`，而 EkoFunc 本身
// 定义在文件**靠后**的位置（它要装 std::function，还要引用 EkoValue）。
// 前向声明让前面的成员函数能用指针类型，定义仍留在原处 —— 只声明不定义，
// 避免同一 TU 里重定义（Object.hpp:36 记的就是这个坑）。
struct EkoFunc;

struct EkoValue {
    // 16 字节 tagged value：一个 8 字节 payload union + 一个**独立**的 tag 字段
    // （对齐后 struct 正好 16 字节，tag 后面 7 字节是填充）。
    //
    //   payload union (raw[0..7])              tag（偏移 8）
    //     i / d / p                            T
    //     raw[0]   字符串内联标志 + 长度（bit0 = 内联，其余 7 位 = 长度）
    //     raw[1..7] 内联字符串内容（最长 7 字节）
    //
    // 这正是 interpreter/core/Value.hpp 里 VM 的 Value 早就在用的形状
    // （ValueType + union{as_int,as_float,as_object,as_bool}，也是 16 字节），
    // 原生侧之前是 80 字节的「全字段并排」结构。
    //
    // 为什么要压：80 字节的临时值只能待在栈上，进不了寄存器；80 → 16 之后
    // 一个值占两个通用寄存器，算术路径全程不装箱也不落地。
    //
    // ── 为什么 tag 必须是独立字段，不能挤进 payload 的字节 ──
    // 试过把 tag 放到 raw[15]、payload union 开满 16 字节，这样能内联 14 字节
    // 字符串（更接近 std::string 的 SSO 上限 15）。在**还没有引用计数**的那一版上
    // 实测过，两个变体都真编译计时：
    //
    //   探针                80B      tag@15    tag 独立
    //   probe_speed_loop    0.45s    0.41s     0.16s   ← 1.1x vs 2.7x
    //   probe_speed_arith   0.47s    0.40s     0.17s   ← 1.2x vs 2.8x
    //
    // 原因：tag 独立时一次 16 字节加载就同时拿到 payload 和 tag，两半都能留在
    // 寄存器里；tag 挤进 union 之后每次读 tag 都是一次定偏移的字节读，union
    // 的别名规则还会逼编译器重新加载，2.8 倍的收益被吃掉大半。
    // 「tag 要独立」这个结论不受后来加的引用计数影响 —— 代价来自访存与别名判定，
    // 与析构分支无关。但上面那两行具体数字是无引用计数时量的，别当现状引用；
    // 现行布局的实测数字见 docs §7.5，跑 `python test/bench_ekovalue.py --rss`
    // 可复现。代价是内联字符串只有 7 字节，8 字节以上要 new 一个带引用计数的
    // EkoStr。
    //
    // ── 字符串的归属：为什么内联 + 引用计数，而不是一律 new ──
    // 一律 new 的版本确实能过功能测试，但它是**无界泄漏**：本运行时不回收堆对象，
    // 200 万个 16 字节串就把峰值内存从 3.5MB 推到 243MB，而且 5 百万个就是 600MB。
    // 80 字节版本不漏，是因为 `std::string` 是真成员，它自己的析构会释放堆缓冲。
    // 压成 16 字节后没有成员可言，就只能自己管 —— 照 C++ 的 RAII 做法：
    //   ≤7 字节   内联，一次分配都不做，也不需要计数（对应 std::string 的 SSO）
    //   >7 字节   new EkoStr{rc=1}，拷贝加计数，最后一个引用消失时 delete
    // 这也是 Go 的做法（值是 trivially copyable 的 {ptr,len}，堆对象另有归属机制），
    // 只是 Go 靠 GC 回收，这里靠计数。两条路的**区别只有回收方式**，
    // 值本身的 16 字节形状是一样的。
    //
    // INT 与 NUM 必须分开，不能只用 double：语言规则是
    //     int op int -> int（/ 向零截断）；任一为 float 才提升为 float。
    // 以前只有 NUM(double)，int/float 之分在源头就没了，于是 native 后端
    // 恒按浮点算，与 VM 分歧。
    //
    // 关于 union 的成员互读：标准上属于 UB，但 GCC/Clang 都按预期支持，
    // 而且本项目 VM 侧的 Value 早就是同一个写法。与其在这里另立一套规矩，
    // 不如和参照实现保持一致 —— 真正要防的是「不看 tag 就读成员」，所以下面
    // 每个转换函数都把 tag 判全，不给误读留位置。
    //
    // T::FUNC 是 M1 / G1 新增的：装一个堆上的 EkoFunc*（一等函数值）。
    // 排在**最后**，是为了不改动已有 tag 的数值 —— eko_runtime.h 的注释
    // 反复强调「EkoValue 的 16 字节布局不要动」，tag 值本身也算这个布局
    // 的一部分（跨 TU 传递时两边必须一致）。追加在尾部是最安全的形状。
    enum class T : uint8_t { NIL = 0, INT, NUM, BOOL, STR, VEC, MAP, CHAN, FUNC };

    union {
        long long      i;      // T::INT；T::BOOL 复用（0/1）
        double         d;      // T::NUM
        void*          p;      // 堆指针；bit0 必为 0（new 出来 8 字节对齐）
        // raw 是字符串内联表示的视图，只在 tag == T::STR 时有意义。
        unsigned char  raw[8];
    };
    T tag;

    // 字符串按 C++ / Go 的共同做法管理：短串内联（std::string 的 SSO），
    // 长串上堆并**引用计数**，最后一个引用消失时释放。也就是 C++ 的 RAII：
    // 谁持有谁负责减，值本身不需要知道堆对象的生死。
    //
    // 计数放在 EkoStr 内部而不是 EkoValue 里：payload 只有 8 字节，装不下
    // 「指针 + 计数」两个词。
    //
    // **代价**：EkoValue 不再是 trivially copyable，拷贝/析构都要过一遍
    // 「tag 是不是 STR、是不是内联」的判断。数值路径上这个判断是恒假的分支，
    // 但它不是白拿的：长串那一档（probe_speed_str12）从 0.84x 掉到 0.77x，
    // 即 16 字节串的构造+回收慢约 30%。数值探针基本没受影响（重复实测
    // 2.0x ~ 2.3x，波动比这个差距还大），因为数值路径的 retain/release
    // 立刻被 heapStr() 的判空挡掉。
    // **别假设它不要钱** —— 改这个类之前先跑
    // `python test/bench_ekovalue.py --rss`。
    //
    // 注意规则五里 retain 一定在 release 之前：`operator=` 的入参 `o` 可能是
    // 同一容器里的另一个元素（`items[i] = items[j]`），先释放会误删。
    // 归属 / 别名 / 移动 / realloc / 并发捕获的正确性由
    // test/test_ekovalue_mem.cpp 钉住，用 `python test/bench_ekovalue.py --selftest`
    // 跑（144 项断言）。
    //
    // 注意规则五里 retain 一定在 release 之前：`operator=` 的入参 `o` 可能是
    // 同一容器里的另一个元素（`items[i] = items[j]`），先释放会误删。
    EkoValue() : i(0), tag(T::NIL) {}

    // 所有权：STR（堆串）/ VEC / MAP / FUNC 都带引用计数，拷贝 retain、
    // 析构 release，最后一个引用消失时 delete。见下方 retainPayload/releasePayload。
    //
    // 为什么必须给容器也加计数：以前 EkoVec/EkoMap/EkoFunc 是**刻意不回收**的，
    // `a = append(a, i)` 每轮 new 一个数组再全量拷贝，20k 次就把峰值推到 4.1GB
    // 并 bad_alloc（实测 2026-11-23）。容器不回收不只泄漏：它让「按容量原地写」
    // 无法判断唯一所有权，于是连 append 都只能每次复制。
    EkoValue(const EkoValue& o) : i(o.i), tag(o.tag) { retainPayload(tag, p, raw[0]); }
    EkoValue(EkoValue&& o) noexcept : i(o.i), tag(o.tag) {
        o.i = 0; o.tag = T::NIL;                      // 源置空，移动后由源负责的减计数跳过
    }

    EkoValue& operator=(const EkoValue& o) {
        if (this != &o) {
            // 先把旧 payload 的三要素存下来：i = o.i 会覆盖 union。
            const T oldTag = tag;
            void* const oldP = p;
            const unsigned char oldFirst = raw[0];
            i = o.i; tag = o.tag;
            retainPayload(tag, p, raw[0]);
            releasePayload(oldTag, oldP, oldFirst);
        }
        return *this;
    }
    EkoValue& operator=(EkoValue&& o) noexcept {
        if (this != &o) {
            const T oldTag = tag;
            void* const oldP = p;
            const unsigned char oldFirst = raw[0];
            i = o.i; tag = o.tag;
            o.i = 0; o.tag = T::NIL;
            releasePayload(oldTag, oldP, oldFirst);
        }
        return *this;
    }

    ~EkoValue() { releasePayload(tag, p, raw[0]); }

    // retainPayload / releasePayload 要 new/delete EkoVec 等完整类型，而它们
    // 定义在 EkoValue 之后（EkoValue 必须先定义才能被容器持有）。先声明、
    // 在三个类型都定义完之后再给内联定义。
    static void retainPayload(T t, void* p, unsigned char first);
    static void releasePayload(T t, void* p, unsigned char first);

    // 只在「是字符串且不在内联缓冲里」时给出堆串，其余（含 VEC/MAP）给 nullptr。
    EkoStr* heapStr() const {
        return (tag == T::STR && !(raw[0] & 1u)) ? static_cast<EkoStr*>(p) : nullptr;
    }

    // relaxed 而不是 seq_cst：这里只需要「这个计数本身不被并发写丢」，不需要它给
    // 别的变量建 happens-before（字符串不可变，没有任何跨线程共享的可变状态要
    // 通过 release/acquire 发布）。用默认 seq_cst 会白白多一道全序屏障。
    static void retain(EkoStr* s) {
        if (s) s->rc.fetch_add(1, std::memory_order_relaxed);
    }
    // acq_rel 的 acquire 侧同样是为了析构前把别人对该对象的读写看到；
    // 真正 delete 之前的那次 release 保证了别人的 release 读到的旧值可见。
    static void release(EkoStr* s) {
        if (s && s->rc.fetch_sub(1, std::memory_order_acq_rel) == 1) delete s;
    }

    // 注意：number() 永远产出 NUM，**不做**「整数值的 double 降级成 INT」。
    // 否则字面量 2.0 会被悄悄变成 int 2，与 VM 行为不符。
    static EkoValue integer(long long v) { EkoValue x; x.i = v; x.tag = T::INT;  return x; }
    static EkoValue number(double v)    { EkoValue x; x.d = v; x.tag = T::NUM;  return x; }
    static EkoValue boolean_(bool b)    { EkoValue x; x.i = b ? 1 : 0; x.tag = T::BOOL; return x; }
    static EkoValue nil_() { return EkoValue(); }
    // vec/map 收非空指针：p 为空的 VEC/MAP 不存在，isVec()/isMap() 因此只要比
    // tag，不用再判指针非空（原结构里的指针判空是 OBJECT 标签下区分数组与字典
    // 的手段，现在标签分开了就不需要了）。
    static EkoValue vec(EkoVec* v) { EkoValue x; x.p = v; x.tag = T::VEC; return x; }
    static EkoValue map(EkoMap* m) { EkoValue x; x.p = m; x.tag = T::MAP; return x; }
    static EkoValue chan(EkoChan* c) { EkoValue x; x.p = c; x.tag = T::CHAN; return x; }
    // M1 / G1：一等函数值。p 指向 EkoFunc（定义在 EkoValue 之后）。
    static EkoValue func_(EkoFunc* f) { EkoValue x; x.p = f; x.tag = T::FUNC; return x; }

    bool isFunc() const { return tag == T::FUNC; }

    // 字符串。≤7 字节内联在 raw[1..] 里，一次分配都不做，也不需要计数；
    // 更长则 new 一个引用计数为 1 的 EkoStr。
    //
    // 内联与堆的区分靠 raw[0] 的 bit0：new 出来的指针 8 字节对齐，bit0 必为 0，
    // 内联串强制把它置 1，两者不会混淆。
    //
    // 拷贝堆串是**共享 + 加计数**而非深拷贝。可观察语义一致：eko_runtime.h 里
    // 没有任何一处原地改写字符串内容（拼接 / substr 都造新值），所以「各持一份」
    // 和「共享一份」区分不出来；共享还省一次拷贝。
    static constexpr size_t INLINE_STR_MAX = 7;
    static EkoValue string_(std::string_view s) {
        EkoValue x;
        const size_t n = s.size();
        if (n <= INLINE_STR_MAX) {
            x.i = 0;                                   // 清掉整个 payload，别留旧内容
            x.raw[0] = static_cast<unsigned char>((n << 1) | 1);
            for (size_t k = 0; k < n; ++k) x.raw[1 + k] = static_cast<unsigned char>(s[k]);
        } else {
            // 先填 s 再发布 rc：新对象此刻还不被任何线程看到，relaxed 的 store
            // 足够；真正需要 acq_rel 的是 retain/release 那两条路径。
            EkoStr* h = new EkoStr();
            h->rc.store(1, std::memory_order_relaxed);
            h->s.assign(s);
            x.p = h;
        }
        x.tag = T::STR;
        return x;
    }

    T type() const { return tag; }

    bool isInt() const { return tag == T::INT; }
    bool isNil() const { return tag == T::NIL; }
    bool isNum() const { return tag == T::INT || tag == T::NUM; }
    bool isVec() const { return tag == T::VEC; }
    bool isMap() const { return tag == T::MAP; }
    bool isChan() const { return tag == T::CHAN; }
    bool isStr() const { return tag == T::STR; }

    bool        asBool() const   { return i != 0; }
    EkoVec*     vecp() const     { return static_cast<EkoVec*>(p); }
    EkoMap*     mapp() const     { return static_cast<EkoMap*>(p); }
    EkoChan*    chanp() const    { return static_cast<EkoChan*>(p); }

    // 只在 tag == T::STR 时有效。内联长度被 raw[0] 的 bit1..7 限死（≤7），
    // 绝不会越出 payload 那 8 字节。
    std::string_view asStr() const {
        if (raw[0] & 1u)
            return std::string_view(reinterpret_cast<const char*>(raw) + 1, raw[0] >> 1);
        return std::string_view(static_cast<EkoStr*>(p)->s);
    }

    // 非数值类型必须**显式**返回 0。
    // 不能图省事写成 `tag == T::INT ? (double)i : d`：旧结构里非数值类型的
    // num 成员恒为 0（成员默认初始化），换成 union 之后同一位置装的是 bool
    // 或指针的位模式，读 d 得到的是垃圾浮点数。这个错误 print 完全看不出来
    // —— 只在比较运算和数学函数里暴露，所以 test_valrep 专门钉了这一段。
    double asNum() const {
        switch (tag) {
            case T::NUM: return d;
            case T::INT: return static_cast<double>(i);
            default:     return 0.0;
        }
    }
    // 对齐 VM::toInt：float 向零截断，非数值返回 0。
    // 用 i/d 直读而不是 (long long)asNum()：后者对 INT 要过一趟 double，
    // 超过 2^53 的整数会被尾数截断。
    long long asInt() const {
        switch (tag) {
            case T::INT: return i;
            case T::NUM: return static_cast<long long>(d);
            default:     return 0;
        }
    }

    bool isTrue() const {
        switch (tag) {
            case T::NIL:  return false;
            case T::BOOL: return i != 0;
            case T::INT:  return i != 0;
            case T::NUM:  return d != 0.0;
            // 字符串和容器恒为真。字符串这一条不是「随手写的」：VM 的 Value
            // 只有 NIL/INT/FLOAT/OBJECT/BOOL 五种，字符串是 StringObject 即
            // OBJECT，而 Value::isTrue()（Value.hpp:76）对 OBJECT 一律返回
            // as_object != nullptr —— 所以 "" 在 VM 里是真值。原生侧以前写
            // `!str.empty()`，把空串判成假，两后端在 `if ("" == x)` 这类代码
            // 上直接分叉。这里跟 VM 对齐，别改回去。
            case T::STR:
            case T::VEC:
            case T::MAP:
            case T::CHAN: return true;
            // M1 / G1：函数值恒为真。VM 侧对应的值是 Object（Value::isTrue
            // 对 OBJECT 返回 as_object != nullptr），所以这一条是**对齐**
            // 而不是新造的规则。判据同样重要：`if (f) { ... }` 里的 f 必须
            // 进得去，否则「函数为空」与「函数为真」没法区分。
            case T::FUNC: return true;
        }
        return false;
    }
};
static_assert(sizeof(EkoValue) == 16, "EkoValue 必须保持 16 字节（8 字节 payload + tag + 填充）");

// 数组的槽位模型：**必须与 VM 的 ArrayObject（core/Object.hpp:115-178）逐字段对齐**。
//
// 以前这里是 `std::vector<EkoValue> items`，长度就是 size()，于是「越界写入」
// 一律走 vector 原地扩容 —— 别名**永远**看得见。而 VM 是另一套：
//     length   = 逻辑长度（len() 的返回值）
//     capacity = 已分配槽位数 = slotsFor(length) = length*2 + 4
//     下标 < capacity → 原地扩展 length，对象身份不变（别名可见）
//     下标 >= capacity → 槽位不够，调用方必须**换一个新对象**（别名看不见）
//
// 这个差异是可观测的，不是内部细节：nogc_eq_array.eko 2.4 节就是用
// 「别名长度跟不跟」当仪器量槽位数的。native 侧没有槽位模型，
//     print("len 1 槽位数 =", slotcount(1))   →  native -1（永远量不到边界），
//     print("字面量写[10] 别名 len =", visL(10)) → native 11（越界写原地扩了）
// 两行都与 VM 分歧。修法不是「调个数字」，而是把槽位模型本身补上。
//
// 反例约束：**不能**像 VM 那样把 Value 塞进柔性数组。EkoValue 不是 POD
// （长串带引用计数），core 的 `new (&elements[i]) Value()` + `(char*)obj` 分配
// 在 native 会 UB。所以这里让槽位模型**骑在 std::vector 上**：
//   · slots 是容量为 capacity 的真实槽位，用默认构造的 EkoValue 占位
//   · length 是逻辑长度，与 capacity 分离
// 于是「换对象」仍然由调用方（eko_set）显式做，语义与 VM 完全相同。
struct EkoVec {
    std::atomic<long long> rc{1};  // 引用计数；见 EkoValue::retainPayload
    std::vector<EkoValue> slots;   // 已分配的槽位（size() == capacity）
    size_t length = 0;             // 逻辑长度，len() 用它，**不是** slots.size()

    // 与 ArrayObject::slotsFor(n) 同一个几何：n*2 + 4。两边必须同步改。
    static size_t slotsFor(size_t n) { return n * 2 + 4; }

    size_t capacity() const { return slots.size(); }
    size_t size()   const { return length; }
};

// ── channel（对齐 VM 的 ChannelObject，core/Object.hpp:394-468）──
//
// 与 VM 同一套语义：容量 0 = 无缓冲（send 在满/无缓冲且无人接时挂起），
// 容量 > 0 = 缓冲队列（FIFO），close 只置标记**不清空**缓冲，
// 从「已 close 且取空」的 channel 接收得到 nil。
//
// 阻塞策略与 VM **必须不同**，这不是偷懒：VM 的 goroutine 是字节码级可挂起的
// （op_chan_recv 直接 `park()` 然后 `return 0` 交还 OS 线程），而 native 的
// `go` 是真 OS 线程、没有可挂起的调用栈。所以 native 侧用「真阻塞 + 唤醒」：
// send/recv 阻塞在 cv 上，对面的 send/recv 调 notify 唤醒。容量 0 的
// rendezvous 因此**可用**（VM 当前是一条已知缺陷，见 nogc_eq_chan 缺陷 F）。
//
// 语言层可观测语义（FIFO / capacity / close 后 drain / 取空给 nil）与 VM 一致；
// 差异只在「谁能挂起、挂多久」，对不含 go 的单线程程序完全不可观测 ——
// 而 VM 在单线程下用 blockingRecv / 直接 send，效果相同。
// ── select 的全局等待原语（native）───────────────────────────────────────
//
// select 要同时等 N 个 channel，逐个 channel 的 cv 等不了。这里用一条
// 全局 epoch：任何 channel 的状态变化（send / close / 接收者就位）都让它 +1
// 并 notify。select 在**尝试分支之前**读 epoch，失败后等「epoch 变了」——
// 这样「尝试失败」与「开始等待」之间发生的唤醒不会被丢掉。
inline std::mutex& eko_select_mutex() {
    static std::mutex m;
    return m;
}
inline std::condition_variable& eko_select_cv() {
    static std::condition_variable cv;
    return cv;
}
inline uint64_t& eko_select_epoch_ref() {
    static uint64_t e = 0;
    return e;
}
inline void eko_select_notify() {
    {
        std::lock_guard<std::mutex> lk(eko_select_mutex());
        ++eko_select_epoch_ref();
    }
    eko_select_cv().notify_all();
}
inline uint64_t eko_select_epoch() {
    std::lock_guard<std::mutex> lk(eko_select_mutex());
    return eko_select_epoch_ref();
}
inline void eko_select_wait(uint64_t seen) {
    std::unique_lock<std::mutex> lk(eko_select_mutex());
    eko_select_cv().wait(lk, [&]{ return eko_select_epoch_ref() != seen; });
}

// 主线程标记：已废弃（无缓冲 channel 现在对主线程也做真 rendezvous）。
// 保留一行说明，避免后来人再把它加回 send 的等待谓词里。
struct EkoChan {
    std::vector<EkoValue> buffer;
    size_t capacity;
    bool closed;
    std::mutex m;
    std::condition_variable cv;
    // 正在阻塞等待接收的线程数。无缓冲 channel 的「非阻塞发送」要靠它判断
    // 现在发出去会不会有人接（否则永远返回「发得出去」，等于丢数据）。
    std::atomic<int> waitingRecv{0};

    explicit EkoChan(size_t cap) : capacity(cap), closed(false) {}

    // 缓冲区有空位（或容量 0 无人接时由阻塞路径处理）就立即发送。
    // 返回 false 表示「现在发不进去」：满了，或已关闭。
    bool trySend(const EkoValue& v) {
        std::lock_guard<std::mutex> lk(m);
        if (closed) return false;
        if (capacity > 0 && buffer.size() >= capacity) return false;
        buffer.push_back(v);
        cv.notify_all();
        eko_select_notify();
        return true;
    }

    // 发送，必要时阻塞直到有空位、或 channel 关闭（关闭即放弃这次发送，
    // 对齐 VM op_chan_send 里 `if (chan->isClosed()) DISPATCH();`）。
    //
    // 容量 0 不再阻塞：VM 的 send() 对无缓冲 channel 直接把值放进缓冲区
    // （旧实现如此），native 原来等 `capacity > 0 && …` 恒假 → `ch <- v`
    // 在无缓冲 channel 上**永远挂住**，两端行为完全相反。这里对齐 VM。
    void send(const EkoValue& v) {
        std::unique_lock<std::mutex> lk(m);
        // 容量 0 = 真 rendezvous：必须等「有接收者在等」才算发出去。
        // （主线程也是：先发后收会阻塞 —— 与 Go 一致。）
        cv.wait(lk, [&]{ return closed ||
            (capacity == 0 ? waitingRecv.load() > 0 : buffer.size() < capacity); });
        if (closed) return;
        buffer.push_back(v);
        cv.notify_all();
        eko_select_notify();
    }

    // 阻塞接收 + ok：`v, ok := <-ch`。有值返回 true；关闭且取空返回 false。
    bool recvOk(EkoValue& out) {
        ++waitingRecv;
        eko_select_notify();
        cv.notify_all();          // 唤醒可能在等「有人接」的无缓冲发送方
        std::unique_lock<std::mutex> lk(m);
        cv.wait(lk, [&]{ return !buffer.empty() || closed; });
        --waitingRecv;
        if (!buffer.empty()) {
            out = buffer.front();
            buffer.erase(buffer.begin());
            eko_select_notify();
            return true;
        }
        out = EkoValue::nil_();
        return false;
    }

    // 快速接收：有数据就取；否则返回 false（含已关闭且取空）。
    bool tryRecv(EkoValue& out) {
        std::lock_guard<std::mutex> lk(m);
        if (!buffer.empty()) {
            out = buffer.front();
            buffer.erase(buffer.begin());
            eko_select_notify();
            return true;
        }
        return false;
    }

    // 阻塞接收：等到有数据 / 关闭。关闭且已取空 → 返回 false，调用方给 nil。
    bool recv(EkoValue& out) {
        ++waitingRecv;
        eko_select_notify();
        cv.notify_all();
        std::unique_lock<std::mutex> lk(m);
        cv.wait(lk, [&]{ return closed || !buffer.empty(); });
        --waitingRecv;
        if (!buffer.empty()) {
            out = buffer.front();
            buffer.erase(buffer.begin());
            eko_select_notify();
            return true;
        }
        return false;
    }

    void close() {
        std::lock_guard<std::mutex> lk(m);
        closed = true;
        cv.notify_all();
        eko_select_notify();
    }
};

// 造一个 channel。size < 0 夹到 0（对齐 VM op_chan_make）。
inline EkoValue eko_chan_make(long long size) {
    if (size < 0) size = 0;
    return EkoValue::chan(new EkoChan((size_t)size));
}

// `ch <- v`。非 channel 目标静默忽略（对齐 VM op_chan_send 对非 CHANNEL 的处理）。
inline EkoValue eko_chan_send(const EkoValue& c, const EkoValue& v) {
    if (c.isChan()) c.chanp()->send(v);
    return v;
}

// `<-ch`。非 channel / 已关闭且取空 → nil（对齐 VM op_chan_recv）。
inline EkoValue eko_chan_recv(const EkoValue& c) {
    if (!c.isChan()) return EkoValue::nil_();
    EkoValue out;
    if (c.chanp()->recv(out)) return out;
    return EkoValue::nil_();
}

// `v, ok := <-ch`：阻塞接收。返回 true = 有值；false = 已关闭且取空。
inline bool eko_chan_recv_ok(const EkoValue& c, EkoValue& out) {
    if (!c.isChan()) { out = EkoValue::nil_(); return false; }
    return c.chanp()->recvOk(out);
}

// select 的非阻塞接收：有值就取；已关闭且空 → 就绪、给 nil。
inline bool eko_chan_try_recv(const EkoValue& c, EkoValue& out) {
    if (!c.isChan()) return false;
    EkoChan* ch = c.chanp();
    if (!ch) return false;
    if (ch->tryRecv(out)) return true;
    {
        std::lock_guard<std::mutex> lk(ch->m);
        if (ch->closed) { out = EkoValue::nil_(); return true; }
    }
    return false;
}

// select 内的 `case v, ok := <-ch`：就绪（含 closed 取空）返回 true，
// 并通过 ok 区分「收到值」与「已关闭」。
inline bool eko_chan_try_recv_ok(const EkoValue& c, EkoValue& out, EkoValue& ok) {
    if (!c.isChan()) { out = EkoValue::nil_(); ok = EkoValue::boolean_(false); return false; }
    EkoChan* ch = c.chanp();
    if (!ch) { out = EkoValue::nil_(); ok = EkoValue::boolean_(false); return false; }
    if (ch->tryRecv(out)) { ok = EkoValue::boolean_(true); return true; }
    {
        std::lock_guard<std::mutex> lk(ch->m);
        if (ch->closed) {
            out = EkoValue::nil_();
            ok = EkoValue::boolean_(false);
            return true;
        }
    }
    return false;
}

// select 在等待期间登记/注销「有接收者在等」（只对无缓冲 channel 有意义）。
// 没有它：无缓冲 channel 上的发送方永远看不到 select 的接收者 → 互相等死。
inline void eko_chan_sel_begin(const EkoValue& c) {
    if (!c.isChan()) return;
    EkoChan* ch = c.chanp();
    if (!ch || ch->capacity != 0) return;
    ++ch->waitingRecv;
    ch->cv.notify_all();
    eko_select_notify();
}
inline void eko_chan_sel_end(const EkoValue& c) {
    if (!c.isChan()) return;
    EkoChan* ch = c.chanp();
    if (!ch || ch->capacity != 0) return;
    --ch->waitingRecv;
}

// select 的非阻塞发送：缓冲有空位就发；无缓冲时要求有接收者在等。
inline bool eko_chan_try_send(const EkoValue& c, const EkoValue& v) {
    if (!c.isChan()) return false;
    EkoChan* ch = c.chanp();
    if (!ch) return false;
    {
        std::lock_guard<std::mutex> lk(ch->m);
        // Go：向已关闭的 channel 发送 = panic（这里抛运行期错误，可被 try/catch 接住）
        if (ch->closed)
            EKO_THROW_RUNTIME("运行期错误: 向已关闭的 channel 发送");
    }
    if (ch->capacity == 0 && ch->waitingRecv.load() <= 0) return false;
    return ch->trySend(v);
}

// close(ch)。只认 channel；socket 的 close 由 eko_close 单独处理。
inline EkoValue eko_chan_close(const EkoValue& c) {
    if (c.isChan()) c.chanp()->close();
    return EkoValue::nil_();
}

// 造一个 VM 意义上的数组：length = n，capacity = slotsFor(n)。
inline EkoValue eko_vec_make(size_t n) {
    EkoVec* v = new EkoVec();
    v->slots.resize(EkoVec::slotsFor(n));
    v->length = n;
    return EkoValue::vec(v);
}

// map 的存储与**输出顺序**。
//
// 为什么要自己实现而不用 std::unordered_map：VM 的 MapObject 用的是
// hash*31 链地址法，打印和 range 都是「按桶号 0..bucket_count-1 扫一遍，
// 桶内走链表」（VMOptimized.hpp:185 / :1895）。而 std::unordered_map 的
// 迭代顺序由 libstdc++ 的具体实现、桶数和哈希值共同决定，跟 VM 毫无关系。
// 实测同样两个 map：
//   VM     {"a":1,"b":2} → {a: 1, b: 2}     {"alpha","beta","gamma","delta"}
//                                  → {beta: 2, gamma: 3, delta: 4, alpha: 1}
//   native 同上        → {b: 2, a: 1}     → {gamma, beta, delta, alpha}
//
// 注意 VM 那个「words」用例的输出**不是插入序也不是字典序**，是哈希序。
// 所以想让两边一致，唯一的办法是在 native 侧复刻同一套哈希与遍历，而不是
// 把两边都改成插入序 —— 后者要动 VM 的既有行为，且会改掉一批 .expected 黄金。
//
// 桶数固定 16：VM 的 MapObject::set() 在 entry_count 超过阈值时才扩容，
// 而 set() 里根本没有扩容逻辑（只有 create() 接受 bucket_cap），
// 实际运行的 map 桶数恒为 16。原生侧跟着用 16，桶号才对得上。
// `__` 开头的键是**语言内建的**，不是程序数据：不参与 print、range、len。
//
// 只有一个用途：class 实例靠 `__type` 记着自己的类名，好让 `x.M()` 能在
// 运行期分派（语言里没有指针也没有 vtable，实例就是个普通 map，唯一能当
// 类型线索的就是这一个键）。把它藏起来，实例在用户眼里就等于「他自己写的
// 那些字段的那个 map」。
//
// 与 VM 侧 core/Object.hpp 的 isHiddenKey 是同一套约定（__ 前缀）—— 两边必须一致，
// 否则同一个实例在两个后端打印出不同内容、len 出不同数字。
//
// 函数名带 eko_ 前缀是为了不和 Object.hpp 那个重名：生成的 C++ 只包含本头
// （刻意不依赖任何 VM 头文件），而 main.cpp 会同时 include 两者，同一 TU 里
// 两份 inline 同名定义就是重定义错误。同样的道理让 MapObject / EkoMap 各有
// 一份实现 —— 两条后端的数据模型本来就独立，不是重复。
//
// 函数名唯一，所以**不需要**宏守卫。（core/Object.hpp 那边有个
// EKO_HIDDEN_KEY_DEFINED 守卫；共用一个宏名会让「谁先 include 谁生效」，
// 而这里的两边函数名本来就不同，共用宏只会凭空让其中一个消失。）
inline bool eko_is_hidden_key(const char* k) { return k && k[0] == '_' && k[1] == '_'; }

struct EkoMap {
    static const size_t BUCKETS = 16;
    std::atomic<long long> rc{1};  // 引用计数；见 EkoValue::retainPayload
    // 桶内是链表，**头插法** —— 与 VM 的 set() 里 `newEntry->next = buckets[idx];
    // buckets[idx] = newEntry;` 完全一致。后果是同桶内多个键的遍历顺序是
    // 插入序的**逆序**。这不是可以随手「优化」成尾插的地方：18 个键跨 16 个
    // 桶必然冲突，顺序会直接体现在 print 和 range 的输出上。
    // 验证：键 a0..a9,b0..b7 各自落桶 {a0:15, a1:0, ..., b0:14, b1:15, b2:0, ...}，
    // 头插序为 b2 a1 b3 a2 ... a0，与 VM 实测输出逐个相同。
    //
    // 用 std::list 而不是 vector：旁路索引（见下）存的是节点里 value 的地址，
    // list 节点地址在插入/删除其它键之后仍然稳定，vector 会因扩容全部失效。
    using Bucket = std::list<std::pair<std::string, EkoValue>>;
    std::vector<Bucket> buckets;

    // ── 旁路查找索引（懒建，同 VM 的 MapObject::index_ptr）─────────────
    //
    // 桶数固定 16 是语言可观察的遍历顺序，不能改；20k 键时链长平均 1250，
    // 查找退化成 O(n)（实测 20 万次查找 0.19s，1k 键时 0.03s）。所以另配一张
    // 哈希表只做查找，遍历仍然只由 buckets 决定 —— 输出零变化。
    //
    // 阈值与 VM 侧一致（32）：小 map（字段访问、类实例、模块导出表）不建索引，
    // 不为它们多一次分配。
    static const size_t INDEX_THRESHOLD = 32;
    std::unordered_map<std::string, EkoValue*> indexMap;
    bool indexBuilt = false;
    size_t totalCount = 0;   // 条目总数（含 `__` 内建键）
    size_t hiddenCount_ = 0; // `__` 开头的内建键数

    EkoMap() : buckets(BUCKETS) {}
    EkoMap(const EkoMap&) = delete;            // 深拷贝走 deepCopyEko，不复制对象
    EkoMap& operator=(const EkoMap&) = delete;

    // 与 VM 的 MapObject::get/set 同一套哈希：hash*31 + c，uint32 溢出回绕。
    static uint32_t hashKey(const std::string& k) {
        uint32_t h = 0;
        for (unsigned char c : k) h = h * 31u + c;
        return h;
    }

    void buildIndex() {
        if (indexBuilt) return;
        indexMap.reserve(totalCount * 2 + 8);
        for (auto& b : buckets)
            for (auto& kv : b) indexMap.emplace(kv.first, &kv.second);
        indexBuilt = true;
    }

    EkoValue* find(const std::string& k) {
        if (!indexBuilt && totalCount >= INDEX_THRESHOLD) buildIndex();
        if (indexBuilt) {
            auto it = indexMap.find(k);
            return it == indexMap.end() ? nullptr : it->second;
        }
        for (auto& kv : buckets[hashKey(k) % BUCKETS])
            if (kv.first == k) return &kv.second;
        return nullptr;
    }

    // 注意是 insert(begin) 而非 push_back：VM 侧新条目挂在桶头，
    // 同桶内因此按插入序的逆序遍历。见上面关于头插法的说明。
    void set(const std::string& k, const EkoValue& v) {
        // 与 find 同一条懒建规则：一旦条目数到阈值就先建索引，否则这里会
        // 退化回「扫整条桶链找有没有这个键」，20k 次插入又是 O(n²)。
        if (!indexBuilt && totalCount >= INDEX_THRESHOLD) buildIndex();
        if (indexBuilt) {
            auto it = indexMap.find(k);
            if (it != indexMap.end()) { *it->second = v; return; }
            auto& b = buckets[hashKey(k) % BUCKETS];
            b.push_front({k, v});
            totalCount += 1;
            if (eko_is_hidden_key(k.c_str())) hiddenCount_ += 1;
            indexMap.emplace(k, &b.front().second);
            return;
        }
        auto& b = buckets[hashKey(k) % BUCKETS];
        for (auto& kv : b) {
            if (kv.first == k) { kv.second = v; return; }
        }
        b.push_front({k, v});
        totalCount += 1;
        if (eko_is_hidden_key(k.c_str())) hiddenCount_ += 1;
    }

    size_t count() const { return totalCount; }

    // 真删除：把键值对从桶里摘掉，返回是否删掉了。
    // 必须是 erase 而不是「set(k, nil)」—— 后者条目还在，
    // count()/has()/print 都会继续算它，验证不了删除是否成功。
    bool erase(const std::string& k) {
        auto& b = buckets[hashKey(k) % BUCKETS];
        for (auto it = b.begin(); it != b.end(); ++it) {
            if (it->first == k) {
                if (indexBuilt) indexMap.erase(k);
                if (eko_is_hidden_key(k.c_str())) hiddenCount_ -= 1;
                totalCount -= 1;
                b.erase(it);
                return true;
            }
        }
        return false;
    }

    // 按 VM 的打印/range 顺序产出：桶号升序，桶内链表顺序。
    //
    // 跳过 `__` 开头的内建键（目前只有 `__type`）。VM 侧同名循环里也有这个
    // 跳过 —— 两边必须同步，否则同一个实例在两个后端打印出不同内容。
    template <class F>
    void forEachInVMOrder(F f) const {
        for (const auto& b : buckets)
            for (const auto& kv : b) {
                if (eko_is_hidden_key(kv.first.c_str())) continue;
                f(kv.first, kv.second);
            }
    }

    // 用户可见的条目数：len 用这个，不是 count()。
    //
    // 以前是每次扫全部桶链（O(n)）—— 实测 20 万次 len(map) 在 1000 键上
    // native 0.107s vs VM 0.031s，就是这一条。改成 set/erase 顺手维护的
    // 计数器，O(1)，语义不变（两个计数在同一处增减）。
    size_t visibleCount() const { return totalCount - hiddenCount_; }
};

// ── M1 / G1：一等函数值 ────────────────────────────────────────────────
//
// VM 侧的对应物是 ClosureObject（core/Object.hpp:512）：一个 fnIdx + 一组
// 捕获单元。两边的**能力**必须对等，否则 S5（两后端逐行一致）过不了：
//
//   · 具名函数 `add`        → 函数值（原生侧只是个 thunk，转调 add）
//   · 函数字面量 `func(a){}` → 函数值
//   · `v["k"](x)` / `v[n](x)` → 取到函数值再调
//   · `s["run"]()`          → **绑定方法**：方法 + 已绑好的接收者
//
// 「绑定方法」在 VM 侧是 ClosureObject::bound/receiver 两个字段；原生侧对应
// boundRecv + fn 两段。`s["run"]` 之所以必须给出一个能调的东西而不是 nil，
// 是因为 class 实例在运行期就是一个带 `__type` 的 map，方法只存在于
// eko_method_registry() 里 —— 不显式造出绑定方法，`s["run"]` 恒为 nil。
//
// **为什么用 std::function 而不是函数指针**：形参个数是运行期才知道的
// （`v["add"](1, 2)` 这种调用的实参个数编译期不可知），统一走
// `std::vector<EkoValue>` 才能一套代码覆盖 0..N 元。生成的 C++ 侧为每个
// 具名函数配一个把 vector 拆成具名参数的 adapter，见 eko_func_named。
//
// 前向声明：本块插在 eko_print_impl 之前，而下面三个辅助函数定义在文件更靠后
// 的位置（eko_to_string / eko_panicking / 方法注册表）。只声明签名，定义留给
// 原处 —— 不重复定义，否则同一 TU 里重定义（Object.hpp:36 记的就是这个坑）。
inline std::string eko_to_string(const EkoValue& v);
inline bool& eko_panicking();
inline std::vector<std::pair<std::string, std::function<EkoValue(
    const EkoValue&, const std::vector<EkoValue>&)>>>& eko_method_registry();
inline std::string eko_dispatch_tag(const EkoValue& v);

struct EkoFunc {
    std::atomic<long long> rc{1};  // 引用计数；见 EkoValue::retainPayload
    // 普通函数（具名函数 / lambda）的实现：形参由生成的 adapter 从 args 里
    // 按下标取，self 不在其中。
    std::function<EkoValue(const std::vector<EkoValue>&)> fn;

    // 绑定方法的实现：注册表里的**原样**签名（self 独立成参）。
    //
    // 为什么单独一个 std::function 而不是把 self 塞进 args 的第 0 位：
    //   · 形状更准 —— `s["run"](a, b)` 的「实参」就是 (a, b)，self 不是调用者
    //     传进去的。塞进 args 会让 eko_call_value 的实参个数检查、错误信息里的
    //     「传了 N 个参数」全部偏移 1。
    //   · 与 VM 对齐 —— VM 侧 receiver 是被 `insert` 到 call_stack 的
    //     **实参之下**（locals[0]），不是实参的一部分。
    // 代价是每个绑定方法多一个 std::function 槽位；只在 s["m"] 这种形状上
    // 才会用到，`fn` 在绑定方法上是空的，不产生额外调用层。
    std::function<EkoValue(const EkoValue&, const std::vector<EkoValue>&)> fnSelf;

    // 绑定方法的接收者。未绑定时是 nil。
    //
    // 为什么绑在**函数值**上而不是调用点上：`s["run"]()` 这个形状里，
    // `s["run"]` 与 `()` 在语法上是两棵子树，接收者只能跟着值走。
    // （另一个形状 `s.run()` 是成员调用，编译器直接知道接收者，不走这里。）
    EkoValue boundRecv;
    bool hasBound = false;
    std::string name;

    EkoValue call(const std::vector<EkoValue>& args) const {
        if (hasBound && fnSelf) return fnSelf(boundRecv, args);
        return fn(args);
    }
};

// 具名函数 → 函数值。`name` 只用于打印与错误信息。
inline EkoValue eko_func_named(const char* name, int arity,
                               std::function<EkoValue(const std::vector<EkoValue>&)> f) {
    EkoFunc* fp = new EkoFunc();
    fp->name = std::string(name);
    fp->fn = std::move(f);
    (void)arity;   // 保留：调用点的实参个数检查在 eko_call_value 里做
    return EkoValue::func_(fp);
}

// 造一个**绑定方法**：接收者 + 方法实现（注册表原样的两参签名）。
inline EkoValue eko_bound_method(
        const EkoValue& recv, const char* name,
        std::function<EkoValue(const EkoValue&, const std::vector<EkoValue>&)> f) {
    EkoFunc* fp = new EkoFunc();
    fp->name = std::string(name);
    fp->fnSelf = std::move(f);
    fp->boundRecv = recv;
    fp->hasBound = true;
    return EkoValue::func_(fp);
}

// ── EkoValue 的通用所有权入口（所有堆类型都在这里汇合）──
//
// 位置必须在 EkoVec / EkoMap / EkoFunc 定义之后：EkoValue 的拷贝/析构是内联
// 的，但它们只**调用**下面两个函数，类型完整性问题留给这里。
//
// CHAN 故意不计数：channel 由调度器/线程共同持有，生命周期与协程绑定，
// 不在值语义的所有权体系里（现状也不回收，与本次改动前一致）。
inline void EkoValue::retainPayload(T t, void* p, unsigned char first) {
    switch (t) {
        case T::STR:
            if (!(first & 1u)) retain(static_cast<EkoStr*>(p));
            break;
        case T::VEC:
            static_cast<EkoVec*>(p)->rc.fetch_add(1, std::memory_order_relaxed);
            break;
        case T::MAP:
            static_cast<EkoMap*>(p)->rc.fetch_add(1, std::memory_order_relaxed);
            break;
        case T::FUNC:
            static_cast<EkoFunc*>(p)->rc.fetch_add(1, std::memory_order_relaxed);
            break;
        default:
            break;
    }
}

// ── 迭代释放（不要改成递归 delete）─────────────────────────────────────────
//
// 容器计数减到 0 时**不能**直接 `delete`：EkoVec 的析构会析构每个槽位里的
// EkoValue，后者又减计数、又 delete 下一层……深度等于嵌套层数。
// 实测（2026-12-16，ci_check 在 native 车道抓到）：`test/gc_oom.eko` 建
// 10 万层嵌套数组，程序退出时递归析构直接 0xC00000FD（Windows 栈溢出），
// 门禁从 138/138 掉成 136/138。改成计数之前没有这个问题，因为那时容器
// 根本不回收（全部泄漏）。
//
// 做法是老的「延迟释放」套路：归零的容器进线程本地队列，由最外层的
// releasePayload 统一抽干。抽干时**先把子值也入队、把容器清空**，再 delete
// 容器本身 —— 于是 delete 看到的容器是空的，递归深度恒为 1。
inline std::vector<std::pair<EkoValue::T, void*>>& eko_free_queue() {
    // 故意**不析构**（`new` 出来的，永不 delete）：全局 `EkoValue` 的析构发生在
    // 静态析构阶段，可能晚于 thread_local 对象的析构；那时再往已摧毁的 vector 里
    // 放东西就是 use-after-free。生成代码里顶层 `var m = {...}` 就是全局
    // EkoValue，这条路径真会被走到。
    static thread_local auto* q = new std::vector<std::pair<EkoValue::T, void*>>();
    return *q;
}

inline bool& eko_draining() {
    static thread_local bool draining = false;
    return draining;
}

// 只减计数：容器/函数归零时入队（不 delete），返回「是否入队了」。
inline bool eko_release_nodrain(EkoValue::T t, void* p, unsigned char first) {
    switch (t) {
        case EkoValue::T::STR:
            if (!(first & 1u)) EkoValue::release(static_cast<EkoStr*>(p));
            return false;
        case EkoValue::T::VEC: {
            auto* v = static_cast<EkoVec*>(p);
            if (v->rc.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                eko_free_queue().emplace_back(t, p);
                return true;
            }
            return false;
        }
        case EkoValue::T::MAP: {
            auto* m = static_cast<EkoMap*>(p);
            if (m->rc.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                eko_free_queue().emplace_back(t, p);
                return true;
            }
            return false;
        }
        case EkoValue::T::FUNC: {
            auto* f = static_cast<EkoFunc*>(p);
            if (f->rc.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                eko_free_queue().emplace_back(t, p);
                return true;
            }
            return false;
        }
        default:
            return false;
    }
}

// 把 v 手里的 payload 夺走（v 置 NIL，析构时不会再减一次）并只减计数。
// 「先置空再减」不能反：减计数可能让上层容器归零，而它可能正持有 v。
inline void eko_steal_release(EkoValue& v) {
    const EkoValue::T t = v.tag;
    void* const p = v.p;
    const unsigned char first = v.raw[0];
    v.i = 0;
    v.tag = EkoValue::T::NIL;
    if (t == EkoValue::T::NIL) return;
    eko_release_nodrain(t, p, first);
}

inline void eko_drain_frees() {
    if (eko_draining()) return;          // 已经在抽：交给外层循环
    eko_draining() = true;
    auto& q = eko_free_queue();
    while (!q.empty()) {
        const auto item = q.back();
        q.pop_back();
        switch (item.first) {
            case EkoValue::T::VEC: {
                auto* v = static_cast<EkoVec*>(item.second);
                for (auto& s : v->slots) eko_steal_release(s);
                v->slots.clear();        // 槽位已全 NIL：这里不再触发任何 release
                delete v;
                break;
            }
            case EkoValue::T::MAP: {
                auto* m = static_cast<EkoMap*>(item.second);
                for (auto& b : m->buckets)
                    for (auto& kv : b) eko_steal_release(kv.second);
                for (auto& b : m->buckets) b.clear();
                m->buckets.clear();
                m->indexMap.clear();
                delete m;
                break;
            }
            case EkoValue::T::FUNC: {
                auto* f = static_cast<EkoFunc*>(item.second);
                eko_steal_release(f->boundRecv);
                // 闭包捕获的 EkoValue 在 std::function 里：清空时它们的析构会
                // 入队，由本循环继续处理（draining 已置真，不会嵌套抽干）。
                f->fn = nullptr;
                f->fnSelf = nullptr;
                delete f;
                break;
            }
            default:
                break;
        }
    }
    eko_draining() = false;
}

inline void EkoValue::releasePayload(T t, void* p, unsigned char first) {
    // 数值 / BOOL / NIL / CHAN 不持有任何所有权：直接返回，不碰 TLS 队列
    // （热路径上这行就是全部开销）。
    if (t != T::STR && t != T::VEC && t != T::MAP && t != T::FUNC) return;
    if (eko_release_nodrain(t, p, first)) eko_drain_frees();
}

// 从 map 上按名字取方法；不是方法则返回 nil。
// 与 eko_method_call 的查表判据**逐字相同**（tag::name + 线性扫注册表），
// 差别只在「找不到时返回 nil 而不是抛错」—— 找不到的报错留给调用点，
// 否则 `s["__type"]`（读保留键）也会被当成方法名去查而炸掉。
inline EkoValue eko_method_value(const EkoValue& recv, const std::string& name) {
    if (name.empty()) return EkoValue::nil_();
    const std::string tag = eko_dispatch_tag(recv);
    const std::string key = tag + "::" + name;
    for (const auto& kv : eko_method_registry()) {
        if (kv.first == key) {
            // 打印名用 `Tag.name`，与 VM 侧逐字同形：VM 的方法函数名在
            // Compiler.hpp:713 就是 className + "." + methodName（`S.run`），
            // printValue 打的是 function_table 里那个名字。这里只给方法名
            // 的话两边会打成 `<bound S.run>` / `<bound run>`，S5 不过。
            return eko_bound_method(recv, (tag + "." + name).c_str(), kv.second);
        }
    }
    return EkoValue::nil_();
}

// 调用一个函数值。非函数值**明确报错**，绝不静默返回 nil。
// 错误文案与 VM 的 op_call_closure 那一份对齐到「同一个形状」：说清
// 「调用的不是函数」+「实际取到的是什么」+「怎么改」。
inline EkoValue eko_call_value(const EkoValue& f, const std::vector<EkoValue>& args) {
    if (!f.isFunc()) {
        eko_panicking() = true;
        EKO_THROW_RUNTIME(
            "运行期错误: 试图调用一个不是函数的值（这里是 " + eko_to_string(f) +
            "）。函数只能直接以 `f(...)` 调用，或经变量/索引调用一个**确实装进了"
            "函数**的位置：`ops[\"add\"](1, 2)` 要求 ops 里真的存了函数值。"
            "若这个位置读到的是 nil，多半是那个键没写或名字拼错了。");
    }
    return static_cast<EkoFunc*>(f.p)->call(args);
}

// 与 VM::printValue 对齐的打印（整数值去尾零；浮点走默认 6 位有效数字）
//
// 这里**不碰 iostream**：`std::ostream << int` 第一次会构造 locale facet，
// 实测让进程启动多 1.9ms（fib 这种短程序因此输给 C）。改成往 std::string
// 追加 + snprintf，格式与 `std::ostream` 默认行为一致（%lld / %g）。
inline void eko_print_impl(std::string& out, const EkoValue& v) {
    switch (v.type()) {
        case EkoValue::T::NIL:  out += "nil"; break;
        case EkoValue::T::BOOL: out += (v.i ? "true" : "false"); break;
        case EkoValue::T::INT: {
            char buf[32];
            int n = std::snprintf(buf, sizeof buf, "%lld", v.i);
            out.append(buf, n > 0 ? static_cast<size_t>(n) : 0);
            break;
        }
        case EkoValue::T::NUM: {
            double f = v.d;
            char buf[64];
            int n;
            if (f == std::floor(f) && std::abs(f) < 1e15)
                n = std::snprintf(buf, sizeof buf, "%lld", static_cast<long long>(f));
            else
                n = std::snprintf(buf, sizeof buf, "%g", f);
            out.append(buf, n > 0 ? static_cast<size_t>(n) : 0);
            break;
        }
        case EkoValue::T::STR:  out += v.asStr(); break;
        // 对齐 VMOptimized::printValue（VMOptimized.hpp:181）：数组打成
        // [1, 2, 3]，字典打成 {a: 1, b: 2}。
        //
        // 注意别去对齐 interpreter/vm/VM.hpp:248 那个 printValue —— 它把
        // 字典也打成 <object>，与实际生效的 VMOptimized 不一致。VM 侧自身
        // 有两份实现且行为不同，要改语义得两份一起改。
        case EkoValue::T::VEC: {
            out += '[';
            // 打印按**逻辑长度** length 走，不是槽位数 capacity —— 槽位里下标
            // >= length 的部分是默认 nil。
            const EkoVec* vec = v.vecp();
            for (size_t i = 0; i < vec->length; ++i) {
                if (i) out += ", ";
                eko_print_impl(out, vec->slots[i]);
            }
            out += ']';
            break;
        }
        case EkoValue::T::MAP: {
            out += '{';
            bool first = true;
            v.mapp()->forEachInVMOrder([&](const std::string& k, const EkoValue& val) {
                if (!first) out += ", ";
                out += k;
                out += ": ";
                eko_print_impl(out, val);
                first = false;
            });
            out += '}';
            break;
        }
        case EkoValue::T::CHAN:  out += "<chan>"; break;
        // M1 / G1：函数值打印出名字，与 VM 侧 printValue 的 `<func NAME>` /
        // `<bound NAME>` 逐字同形。
        case EkoValue::T::FUNC: {
            const EkoFunc* f = static_cast<const EkoFunc*>(v.p);
            const std::string nm = (f && !f->name.empty()) ? f->name : std::string("function");
            out += (f && f->hasBound ? "<bound " : "<func ");
            out += nm;
            out += '>';
            break;
        }
    }
}

// 多实参 print 的非末位实参：写「值 + 一个空格」，不换行。
// 调用方（NativeBackend 的多实参发射）已持有 eko_print_guard，这里不再加锁。
inline void eko_print_to(const EkoValue& v) {
    std::string s;
    eko_print_impl(s, v);
    std::fwrite(s.data(), 1, s.size(), stdout);
    std::fputc(' ', stdout);
}

inline std::string eko_to_string(const EkoValue& v) {
    std::string s;
    eko_print_impl(s, v);
    return s;
}

// ── 打印的整行原子性 ──────────────────────────────────────────────
//
// `go` 起了真线程以后，两个协程同时 print 会把 std::cout 交错成
// `worker Aworker Bdone done`。VM 侧靠 VMOptimized::printMutex() 解决，
// 这里用一把**递归**互斥锁对等实现：
//
//   * 递归而不是普通 mutex，是因为多实参 print 会发成「逐实参写入 → 空格 →
//     最后一次写入 + 换行」多条语句（见 NativeBackend 里 PrintExpr 的发射），
//     要拿到整行原子性就得让调用方先持锁；锁内部再调 eko_println 重入同一把
//     锁，普通 mutex 到这里就自锁死了。
//   * 递归锁的代价是每次加解锁两次原子操作，比 VM 侧的单次加解锁慢一点，
//     但只有 print 走这条路；纯计算代码不碰。
// 进程里是否起过协程（`go`）。只有起过才需要 print 锁与调度器 —— 单线程
// 程序完全跳过，省掉 std::recursive_mutex / EkoScheduler 的首次初始化
// （实测 MinGW 上这两样各 ~1.2ms，短程序启动因此输给 C）。
inline bool& eko_has_go() {
    static bool v = false;
    return v;
}

#if defined(EKO_NO_THREADS)
// 程序里没有 `go`：进程只有主线程，print 不需要行锁。
// 整个 class 不引用 mutex，连 libwinpthread 都不会被链接进来。
class eko_print_guard {
public:
    eko_print_guard() = default;
    eko_print_guard(const eko_print_guard&) = delete;
    eko_print_guard& operator=(const eko_print_guard&) = delete;
};
#else
inline std::recursive_mutex& eko_print_mutex() {
    static std::recursive_mutex m;
    return m;
}

// 多实参 print 的行级守卫。单线程时完全不碰 mutex；起过 go 才加锁。
// 锁是递归的：多实参 print 先持有外层 guard，末位的 eko_println 再重入。
class eko_print_guard {
public:
    eko_print_guard() {
        if (eko_has_go()) { eko_print_mutex().lock(); locked_ = true; }
    }
    ~eko_print_guard() { if (locked_) eko_print_mutex().unlock(); }
    eko_print_guard(const eko_print_guard&) = delete;
    eko_print_guard& operator=(const eko_print_guard&) = delete;
private:
    bool locked_ = false;
};
#endif

inline void eko_println(const EkoValue& v) {
    eko_print_guard g;
    std::string s;
    eko_print_impl(s, v);
    s.push_back('\n');
    std::fwrite(s.data(), 1, s.size(), stdout);
    std::fflush(stdout);   // 与原来 std::endl 的逐行刷新一致
}

// 数值实参的 print 快路径：**不构造 std::string**，于是连 libstdc++ 都不用
// 链接（`std::string` 的任何调用都会把 libstdc++-6.dll 拉进导入表，实测
// +1.4ms 启动）。格式与 eko_print_impl 的 INT/NUM 分支逐字节相同。
inline void eko_println_int(long long v) {
    eko_print_guard g;
    char buf[32];
    int n = std::snprintf(buf, sizeof buf, "%lld", v);
    buf[n++] = '\n';
    std::fwrite(buf, 1, static_cast<size_t>(n), stdout);
    std::fflush(stdout);
}
inline void eko_println_num(double v) {
    eko_print_guard g;
    char buf[64];
    int n;
    if (v == std::floor(v) && std::abs(v) < 1e15)
        n = std::snprintf(buf, sizeof buf, "%lld", static_cast<long long>(v));
    else
        n = std::snprintf(buf, sizeof buf, "%g", v);
    buf[n++] = '\n';
    std::fwrite(buf, 1, static_cast<size_t>(n), stdout);
    std::fflush(stdout);
}

// ── defer ─────────────────────────────────────────────────────────────────
//
// 函数级的延迟调用栈，析构时按**后进先出**执行，对齐 Go 的 `defer`。
//
// 为什么是 RAII 而不是「在每个 return 前插一遍」：
//   eko 的函数体里有早退（`return`）、嵌套块、循环 break，codegen 侧要在
//   每个出口都记得倒栈，漏一个就是静默的语义错误。交给析构函数后，出口点
//   只有一个 —— 函数体结束（含 return 提前返回）。
//
// 声明位置必须在函数体**第一行**：
//   C++ 局部量按声明逆序析构。放最前面 ⇒ 最后析构 ⇒ defer 跑的时候
//   其他局部量仍然活着，defer 体里读它们（`defer print(name)`）才安全。
//   放到后面会让 defer 看到已析构的对象。
//
// 递归安全：栈是 C++ 栈上的普通对象，每层调用各有一份，不会互相污染。
// panic 展开标记。由**任何运行期错误**的抛出点置位，由 ~eko_defer_stack 读取。
//
// 为什么需要：C++ 里抛异常必然栈展开，于是 `eko_defer_stack` 的析构函数照样
// 被调用、defer 照样执行。而 VM 侧 op_panic **明确不跑 defer**
// （VMOptimized.hpp op_panic 处的注释写「panic 不执行 defer」）；方法找不到
// 那类运行期错误 VM 是 `running = false; return 0`，同样不展开、不跑 defer。
// 不置这个位的话就会有两处两端不一致：
//   1. `defer cleanup(); panic("x")` —— native 打出 CLEANUP RAN，VM 不打。
//      （test/verify_panic_input.py 的 panic_no_defer 断言）
//   2. `defer cleanup(); x.NoSuchMethod()` —— 同上，native 跑、VM 不跑。
//
// 置位后**不复位**：运行期错误之后程序立即终止，没有「恢复执行」这条路径。
// 将来若实现 recover()，必须在 recover 里清掉它。
inline bool& eko_panicking() {
    static bool v = false;
    return v;
}

class eko_defer_stack {
public:
    eko_defer_stack() = default;
    eko_defer_stack(const eko_defer_stack&) = delete;
    eko_defer_stack& operator=(const eko_defer_stack&) = delete;
    ~eko_defer_stack() {
        // panic 展开途中：不跑 defer，与 VM 的 op_panic 一致。见 eko_panicking()。
        if (eko_panicking()) return;
        // 逆序遍历 = 后进先出。故意不用 for 循环正序，那是先进先出，
        // 与 Go 的 defer 相反（test_defer 的 cleanup 1 / cleanup 2 会反着打）。
        for (auto it = fns_.rbegin(); it != fns_.rend(); ++it) {
            (*it)();
        }
    }
    void push(std::function<void()> f) { fns_.push_back(std::move(f)); }
private:
    std::vector<std::function<void()>> fns_;
};

inline void eko_println_str(const std::string& s) {
    eko_print_guard g;
    std::fwrite(s.data(), 1, s.size(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

// ── 算术（对齐 VM 的 OP_*_INT：int op int -> int，/ 向零截断；夹带 float 才提升）──
inline EkoValue eko_add(const EkoValue& a, const EkoValue& b) {
    if (a.isStr() || b.isStr())
        return EkoValue::string_(eko_to_string(a) + eko_to_string(b));
    if (a.isInt() && b.isInt()) return EkoValue::integer(a.i + b.i);
    return EkoValue::number(a.asNum() + b.asNum());
}

// `s = s + e` 专用：唯一所有权的堆串原地追加（std::string 的容量几何增长），
// 否则退化成 eko_add。
//
// 与 eko_append_reuse 同一条规则：只由 emitAssign 在「目标变量 == 左操作数」
// 时发射。rc == 1 说明没有别名能观察这次内容追加，而调用点随后会把 s 重新
// 赋成同一对象，所以语义与「造新串再赋值」逐字节相同。
//
// 自拼接（`s = s + s`）必须排除：两个实参是同一个 EkoStr，append 时源与目标
// 重叠是 UB。
inline EkoValue eko_add_reuse(const EkoValue& a, const EkoValue& b) {
    if (a.isStr() && b.isStr()) {
        EkoStr* hs = a.heapStr();
        if (hs && hs->rc.load(std::memory_order_relaxed) == 1
               && b.heapStr() != hs) {
            EkoValue out = a;                  // retain：调用方 + out
            const std::string_view bs = b.asStr();
            hs->s.append(bs.data(), bs.size());
            return out;
        }
    }
    return eko_add(a, b);
}
inline EkoValue eko_sub(const EkoValue& a, const EkoValue& b) {
    if (a.isInt() && b.isInt()) return EkoValue::integer(a.i - b.i);
    return EkoValue::number(a.asNum() - b.asNum());
}
inline EkoValue eko_mul(const EkoValue& a, const EkoValue& b) {
    if (a.isInt() && b.isInt()) return EkoValue::integer(a.i * b.i);
    return EkoValue::number(a.asNum() * b.asNum());
}
// ── panic（P0-1）────────────────────────────────────────────────────────
//
// 与 VM 的 op_panic 逐字节对齐。VM 那边 op_panic 只做一件事：
//     error_message = "panic: " + valueToString(val)
// 再由 main.cpp 打成一行 `错误 [0:0]: <error_message>` 然后 return 1。
// 所以这里让 what() **自带那个前缀**，生成的 main() 只要
// `std::cerr << p.what()` 就能得到与 VM 完全相同的一行，不需要各自拼格式。
//
// 单独一个异常类型（而不是复用 std::runtime_error）是为了让生成的 main()
// 能把它与「方法找不到」那类运行期错误分开：**panic 的退出码是 1**，
// 而后者实测两端都是 0。混在一个 catch 里就区分不出来。
class EkoPanic : public std::exception {
    std::string msg_;
public:
    explicit EkoPanic(std::string m) : msg_(std::move(m)) {}
    const char* what() const noexcept override { return msg_.c_str(); }
};

// v 缺省为 nil：`panic()` 空参等价于 `panic(nil)`，与 Go 一致，仍然终止程序。
// 此前空参在两侧都是**静默无操作**（Compiler.hpp 那边被 `argRegs.size() >= 1`
// 挡住，落进链尾「未知内置函数，生成 nil」），已一并修掉。
[[noreturn]] inline void eko_panic(const EkoValue& v = EkoValue::nil_()) {
    // 置展开标记，让栈展开途中析构的 eko_defer_stack 不执行 defer
    // —— 与 VM 的 op_panic「不跑 defer」对齐。详见 eko_panicking()。
    eko_panicking() = true;
    // 原始消息（不带 `错误 [0:0]: ` 前缀）：try/catch 的 e 要拿到它，
    // 与 VM 的 error_message 逐字节一致；main 兜底打印时再补前缀。
    std::string raw = std::string("panic: ") + eko_to_string(v);
#if defined(EKO_NO_EXCEPTIONS)
    ::eko_fatal(raw);
#else
    throw EkoPanic(std::move(raw));
#endif
}

// assert(cond, msg)：条件为假时 panic，为真时返回 nil。
//
// 与 VM 侧 Compiler.hpp 的 assert 分支对齐：
//   VM 侧编译成 OP_JUMP_IF_FALSE + OP_PANIC，native 侧直接判断。
// 行号在编译期获取（VM 没有行号信息），嵌入 panic 消息。
inline EkoValue eko_assert(const EkoValue& cond, const EkoValue& msg, long long line) {
    if (!cond.isTrue()) {
        std::string m = "assert failed at line " + std::to_string(line) + ": ";
        if (msg.isStr()) {
            m += std::string(msg.asStr());
        } else {
            m += eko_to_string(msg);
        }
        eko_panic(EkoValue::string_(m));
    }
    return EkoValue::nil_();
}

// ── P0-2：除零守卫 ──────────────────────────────────────────────────────
//
// **只在除数是数值零时拦**，与 VM 侧 Compiler.hpp emitDivZeroGuard 同进同退。
//
// 非数值除数（字符串 / nil / bool / 数组）不在这里拦：那些值经 asNum()/asInt()
// 会得到 0，但那不是除零而是**类型错误** —— VM 的 op_div_int 在非 float 分支里
// 用 toInt，对非数值同样给 0，于是 `1 / "abc"` 两端今天都静默返回 0。
// 在这里一并拦的话，native 会在 VM 返回 0 的地方抛错：那是**新造**出来的
// 两端不一致，比原来的静默 0 更糟。类型错误是另一笔独立的债。
inline void eko_div_zero_guard(const EkoValue& b) {
    // isNum() 覆盖 INT 与 NUM，所以 int 0 / 0.0 / -0.0 三种都会命中
    //（-0.0 == 0.0 为真）。
    if (b.isNum() && b.asNum() == 0.0) eko_panic(EkoValue::string_("除数为 0"));
}

inline EkoValue eko_div(const EkoValue& a, const EkoValue& b) {
    // 旧行为是「除零返回 0」，与两个 VM 的除零保护一致（VM 也不是 IEEE Inf）。
    // P0-2 已把「除零」改成 panic：字面量 0 由 SemanticAnalyzer 在编译期拦，
    // 动态除数由 eko_div_zero_guard 在这里拦，消息与 VM 侧逐字节相同。
    //
    // 下面那两个 `!= 0 ? … : 0` 三元**不能删**。数值零已经在守卫里 panic 了，
    // 所以它们现在只为**非数值除数**可达（asNum() 给 0.0）：删掉会让
    // `1 / "abc"` 从 0 变成 1.0/0.0 = +Inf —— 既改了行为，又与 VM 不一致。
    eko_div_zero_guard(b);
    if (a.isInt() && b.isInt())
        return b.i != 0 ? EkoValue::integer(a.i / b.i) : EkoValue::integer(0);
    double d = b.asNum();
    return EkoValue::number(d != 0.0 ? a.asNum() / d : 0.0);
}
inline EkoValue eko_mod(const EkoValue& a, const EkoValue& b) {
    // 任一侧是 float 时按 C/Go 的 fmod 语义（7.5 % 2 = 1.5）；两个整数
    // 才先各自向零截断再取余。除零守卫对两种类型都先 panic（与 VM 同口径）。
    eko_div_zero_guard(b);
    // isNum() 且 !isInt() 就是浮点（tag == NUM）。非数值操作数（字符串等）
    // 不走浮点路径：那会让 `1 % "abc"` 从 0 变成 NaN，是无关的行为改动。
    const bool aFloat = a.isNum() && !a.isInt();
    const bool bFloat = b.isNum() && !b.isInt();
    if (aFloat || bFloat)
        return EkoValue::number(std::fmod(a.asNum(), b.asNum()));
    long long d = b.asInt();
    return d != 0 ? EkoValue::integer(a.asInt() % d) : EkoValue::integer(0);
}
inline EkoValue eko_neg(const EkoValue& a) {
    if (a.isInt()) return EkoValue::integer(-a.i);
    return EkoValue::number(-a.asNum());
}

// ── 类型转换内建（对齐 VM 的 OP_FLOAT_TO_INT / OP_INT_TO_FLOAT /
//    OP_FLOAT_TO_STRING）──
// 注意 int() 并不解析字符串：VM 的 toFloat 对非数值一律返回 0.0，
// 所以 int("123") 在 VM 里是 0（不是 123）。这里保持一致，不"顺手修正"。
// int()：任意值 → 整数。
// STR 走字符串解析，否则 int("7") 会静默得 0（VM 侧已在
// VMOptimized::toIntConvert 做同样处理，两后端口径必须一致）。
// 解析失败返回 0，与 VM 的 OP_STRING_TO_INT 容错一致（语言无 error 通道）。
// 用 asInt() 而不是 (long long)asNum()：后者对 INT 要过一趟 double，
// 超过 2^53 的整数会被尾数截断。
inline EkoValue eko_int(const EkoValue& x) {
    if (x.isStr()) {
        try { return EkoValue::integer(std::stoll(std::string(x.asStr()))); }
        catch (...) { return EkoValue::integer(0); }
    }
    return EkoValue::integer(x.asInt());
}
inline EkoValue eko_float(const EkoValue& x) {
    if (x.isStr()) {
        try { return EkoValue::number(std::stod(std::string(x.asStr()))); }
        catch (...) { return EkoValue::number(0.0); }
    }
    if (x.isNum()) return EkoValue::number(x.asNum());
    return EkoValue::number(0.0);
}
inline EkoValue eko_string(const EkoValue& x) { return EkoValue::string_(eko_to_string(x)); }

// ── append：返回**新**数组（对齐 VM 的 OP_APPEND，它同样复制后返回）──
//
// VM 的 OP_APPEND 造的新对象用 slotsFor(新长度) 定槽位（VMOptimized op_append：
// ArrayObject::create(n+1)），所以这里也必须按槽位模型造，不能只 push_back ——
// 否则 append 出来的数组 capacity 会被 std::vector 的增长策略决定（1,2,4,8…），
// 与 slotsFor 的 n*2+4 不同，后续越界写的边界就跟着错。
inline EkoValue eko_append(const EkoValue& arr, const EkoValue& elem) {
    size_t n = arr.isVec() ? arr.vecp()->length : 0;
    EkoVec* nv = new EkoVec();
    nv->slots.resize(EkoVec::slotsFor(n + 1));
    for (size_t i = 0; i < n; ++i) nv->slots[i] = arr.vecp()->slots[i];
    nv->slots[n] = elem;
    nv->length = n + 1;
    return EkoValue::vec(nv);
}

// `x = append(x, e)` 专用：唯一所有权时按容量原地追加，否则退化成 eko_append。
//
// 只由 NativeBackend 在**确认目标变量就是 append 的第一个实参**时发射（见
// emitAssign 的 append 分支）。普通 `append(a, e)` 仍走上面的复制语义，
// 所以「调用 append 但丢掉返回值」不会意外改到 a。
//
// rc == 1 是安全条件：每个持有者都是一个 EkoValue，拷贝即 retain。唯一持有
// 意味着没有别名能看到这次原地写；而且调用点是 `x = ...`，返回后 x 会被重新
// 赋值成同一个对象（返回前先 retain，避免赋值时把唯一的引用释放掉）。
inline EkoValue eko_append_reuse(const EkoValue& arr, const EkoValue& elem) {
    if (arr.isVec()) {
        EkoVec* v = arr.vecp();
        // 自引用（`x = append(x, x)`）：elem 与 arr 是同一个对象。原地写会让
        // x[k] 指向**改过的自己**，而复制语义下它指向旧对象 —— 这是可观察的
        // 差异（`x[len(x)-1] == x`）。必须退回复制。
        const bool selfRef = elem.isVec() && elem.vecp() == v;
        if (!selfRef && v->rc.load(std::memory_order_relaxed) == 1
                && v->length < v->slots.size()) {
            EkoValue out = arr;              // retain：调用方 + out 各一份
            const size_t newLen = v->length + 1;
            // cap() 的口径必须跟 VM 完全一致：VM 的 op_append 每次都造一个
            // slotsFor(len+1) 的新数组，所以 append 之后 cap 是**跟着长度走**
            // 的。原地复用如果让 cap 停在旧值，`x = append(x, e)` 之后两端
            // 打出的 cap 会不同（137 例里 cap 用例恰好没覆盖「写回自己」这个
            // 形状，所以这种偏差不会被现有门禁抓到）。resize 只补差额
            // （每次 2 个槽位），底层 vector 的容量按几何增长摊还，仍然是 O(1)。
            const size_t want = EkoVec::slotsFor(newLen);
            if (v->slots.size() < want) v->slots.resize(want);
            v->slots[v->length] = elem;
            v->length = newLen;
            return out;
        }
    }
    return eko_append(arr, elem);
}

// ── 比较（数值可跨 INT/NUM 混比，对齐 VM 的 valuesEqual）──
inline EkoValue eko_eq(const EkoValue& a, const EkoValue& b) {
    // 数值混比：2 == 2.0 为 true。VM 那边 op_eq 用 valuesEqual 就是这个语义；
    // 这里若按 tag 先判会与之分歧。
    if (a.isNum() && b.isNum()) return EkoValue::boolean_(a.asNum() == b.asNum());
    if (a.type() != b.type()) return EkoValue::boolean_(false);
    switch (a.type()) {
        case EkoValue::T::BOOL: return EkoValue::boolean_(a.i == b.i);
        case EkoValue::T::STR:  return EkoValue::boolean_(a.asStr() == b.asStr());
        case EkoValue::T::NIL:  return EkoValue::boolean_(true);
        // 容器按**指针**比，不比内容。这不是随便选的：VM 的 valuesEqual
        // （VMOptimized.hpp:387）对两个 OBJECT 只有双方都是 STRING 时才走
        // 内容比较，其余一律回落到 Value::operator==，也就是
        // as_object == other.as_object —— 纯指针相等。所以 VM 里
        //   var b = a; a == b   -> true  （同一对象）
        //   [1, 2] == [1, 2]     -> false （两个对象）
        // 原生侧以前根本没有容器分支，所有容器比较一律 false，连别名数组
        // 都不相等。这里补上，两后端才一致。
        case EkoValue::T::VEC:  return EkoValue::boolean_(a.p == b.p);
        case EkoValue::T::MAP:  return EkoValue::boolean_(a.p == b.p);
        case EkoValue::T::CHAN: return EkoValue::boolean_(a.p == b.p);
        // M1 / G1：函数值按**指针**比，与容器同一条规则（VM 的
        // valuesEqual 对非字符串 OBJECT 一律比指针）。后果要说清楚：
        // `var f = add; print(f == add)` 为 **false** —— 两个值是两次
        // 造出来的两个 EkoFunc。这是本语言「同函数不同值」的既有形状，
        // 不是新造的特例；要问「是不是同一个」得自己存一个字段比。
        case EkoValue::T::FUNC: return EkoValue::boolean_(a.p == b.p);
        // INT/NUM 走不到这里：上面的 isNum 分支已经兜住了。
        case EkoValue::T::INT:
        case EkoValue::T::NUM:  break;
    }
    return EkoValue::boolean_(false);
}
inline EkoValue eko_ne(const EkoValue& a, const EkoValue& b) { return EkoValue::boolean_(!eko_eq(a, b).asBool()); }
inline EkoValue eko_lt(const EkoValue& a, const EkoValue& b) { return EkoValue::boolean_(a.asNum() <  b.asNum()); }
inline EkoValue eko_le(const EkoValue& a, const EkoValue& b) { return EkoValue::boolean_(a.asNum() <= b.asNum()); }
inline EkoValue eko_gt(const EkoValue& a, const EkoValue& b) { return EkoValue::boolean_(a.asNum() >  b.asNum()); }
inline EkoValue eko_ge(const EkoValue& a, const EkoValue& b) { return EkoValue::boolean_(a.asNum() >= b.asNum()); }

// ── 逻辑（短路在生成器侧用三元实现，这里给非短路版本备用）──
inline EkoValue eko_not(const EkoValue& a) { return EkoValue::boolean_(!a.isTrue()); }
inline bool eko_truthy(const EkoValue& a) { return a.isTrue(); }

// ── 输入（最小实现：读一行）──
//
// 用 stdio 而不是 std::getline：后者同样会拉进 iostream 的 locale 初始化，
// input 程序启动也跟着变慢。行为对齐 getline：去掉行尾 \n，EOF 给空串。
inline std::string eko_read_line() {
    std::string line;
    char buf[4096];
    while (std::fgets(buf, static_cast<int>(sizeof buf), stdin)) {
        line += buf;
        if (!line.empty() && line.back() == '\n') { line.pop_back(); break; }
    }
    return line;
}
inline EkoValue eko_input() {
    return EkoValue::string_(eko_read_line());
}
inline EkoValue eko_input(const std::string& prompt) {
    std::fwrite(prompt.data(), 1, prompt.size(), stdout);
    std::fflush(stdout);
    return EkoValue::string_(eko_read_line());
}

// ── 容器原语（对齐 VM 的 LIST/DICTIONARY 行为）──

// 索引：a[i]（数组按整数下标）；m[k]（字典按字符串键）；s[i]（字符串按字节取
// 单字符，返回长度 1 的字符串，越界 nil）—— 对齐 VM 的 OP_GET_ELEM。
// 下标用 k.asInt()：VM 的 op_get_elem 是 toInt(寄存器)，float 下标也能寻址
// （向零截断），所以这里不能用 k.type == T::NUM 卡死。
inline EkoValue eko_index(const EkoValue& c, const EkoValue& k) {
    if (c.isVec()) {
        if (k.isNum()) {
            long long i = k.asInt();
            if (i >= 0 && i < (long long)c.vecp()->length)
                return c.vecp()->slots[(size_t)i];
        }
        return EkoValue::nil_(); // 越界 → nil（对齐 VM）
    }
    if (c.isMap()) {
        std::string key = eko_to_string(k);
        if (const EkoValue* p = c.mapp()->find(key)) return *p;
        // M1 / G1：未命中时退到「按方法名取绑定方法」。判据与
        // eko_method_value 一致（tag::name + 注册表线性扫），失败给 nil
        // 而不是抛错 —— 抛错的话 `s["__type"]` 这类读保留键也会被炸掉。
        //
        // VM 侧对应 op_get_elem 里那一份（同样在 find 未命中后兜底）。
        // 两边必须同形，否则 `s["run"]()` 一个后端 9、另一个报「不是函数」。
        return eko_method_value(c, key);
    }
    if (c.isStr() && k.isNum()) {
        const std::string_view s = c.asStr();
        long long i = k.asInt();
        if (i >= 0 && i < (long long)s.size()) {
            // 按字节下标取完整 UTF-8 码点（续字节位置返回 nil），对齐 VM
            size_t n = 1;
            unsigned char b0 = (unsigned char)s[(size_t)i];
            // 续字节（0x80..0xBF）不是码点起点，VM 在这种下标上给 nil。
            // 少了这一句，下面三个 if 全不命中，n 停在 1，于是把半个 UTF-8
            // 序列当成一个单字节字符串吐出去 —— 打印时是非法 UTF-8，
            // 控制台显示成 U+FFFD。用 "你a好" 取 [1]/[2]/[5]/[6]、
            // "a😀b" 取 [2]/[3]/[4] 都能触发。
            if (b0 >= 0x80 && b0 < 0xC0) return EkoValue::nil_();
            if (b0 >= 0xF0) n = 4; else if (b0 >= 0xE0) n = 3; else if (b0 >= 0xC0) n = 2;
            if ((size_t)i + n > s.size()) return EkoValue::nil_();
            return EkoValue::string_(s.substr((size_t)i, n));
        }
        return EkoValue::nil_();
    }
    return EkoValue::nil_(); // 标量索引 → nil
}

// 切片：`v[low:high]`。任一端传 nil 表示「这一端没写」。
//
// 边界规则（与 VM 的 op_slice_expr 逐条对应，改一处必须同步另一处）：
//   low  缺省 = 0；high 缺省 = 长度（vec / 字符串）
//   low  < 0        → 夹到 0
//   high > 长度     → 夹到长度
//   low  > high     → high = low，结果是**空**切片而不是报错
//   非 vec / 非字符串 → nil（不是抛错，也不是当成空串）
//
// 为什么负下标夹到 0 而不是从末尾倒数：Go 那样做，但 VM 的 op_slice_expr
// 写的是 `if (low < 0) low = 0`，且这个 opcode 从来没有被发射过（没有
// AST 节点，也没有 parser 产出），所以它表达的是「夹到 0」这个意图。
// 两边要改就一起改成末尾倒数，不能一个夹 0 一个倒数。
inline EkoValue eko_slice(const EkoValue& v, const EkoValue& lo, const EkoValue& hi) {
    if (v.isVec()) {
        const size_t len = v.vecp()->length;
        long long low  = lo.isNil() ? 0 : (lo.isNum() ? lo.asInt() : 0);
        long long high = hi.isNil() ? static_cast<long long>(len)
                                     : (hi.isNum() ? hi.asInt()
                                                    : static_cast<long long>(len));
        // 夹边界的**顺序**要紧：`a[99:]` 的 low=99、high 缺省=len=5，
        // 若先执行 `if (low > high) high = low`，high 就被拉到 99，
        // 后面再怎么夹 low 也来不及 —— 循环于是从下标 99 一直读到越界，
        // 打印出一长串垃圾（实测 120 个 nil）。先把两个端各自夹进
        // [0, len]，再处理 low>high 的「取空」，就稳了。
        if (low < 0) low = 0;
        if (low > static_cast<long long>(len)) low = static_cast<long long>(len);
        // 负 high（`a[:-1]`）夹到 0，结果是**空数组**而不是 nil。
        // 原来这里 `if (high < 0) return nil;`，而 VM 的 op_slice_expr 只做
        // `if (low > high) high = low` —— low 已是 0、high 是负数，于是
        // high 被拉回 0，VM 得空数组、native 得 nil。夹到 0 两边就一致了。
        if (high < 0) high = 0;
        if (high > static_cast<long long>(len)) high = static_cast<long long>(len);
        if (low > high) high = low;
        // 与 eko_append 同一形状：new 一个 EkoVec 逐元素搬（元素是 EkoValue，
        // 拷贝走的是共享 + 引用计数，见 EkoValue 的拷贝构造）。
        EkoVec* nv = new EkoVec();
        const size_t n = (size_t)(high - low);
        nv->slots.resize(EkoVec::slotsFor(n));
        for (long long i = low; i < high; ++i)
            nv->slots[(size_t)(i - low)] = v.vecp()->slots[(size_t)i];
        nv->length = n;
        return EkoValue::vec(nv);
    }
    if (v.isStr()) {
        const std::string_view s = v.asStr();
        const long long len = static_cast<long long>(s.size());
        long long low  = lo.isNil() ? 0 : (lo.isNum() ? lo.asInt() : 0);
        long long high = hi.isNil() ? len : (hi.isNum() ? hi.asInt() : len);
        // 顺序与上面 vec 分支一致：先把两端各自夹进 [0, len]，再取空。
        // 反过来写（先 `low > high` 后夹 low）会让 `s[99:]` 越界读。
        if (low < 0) low = 0;
        if (low > len) low = len;
        // 负 high（`s[:-1]`）夹到 0，与 VM 的 op_slice_expr 字符串分支一致。
        // 早先这里是 `if (high < 0) return nil;`，于是 `s[:-1]` 两边一个空串
        // 一个 nil。改成和夹其它边界一样夹进合法区间。
        if (high < 0) high = 0;
        if (high > len) high = len;
        if (low > high) high = low;
        return EkoValue::string_(std::string(s.substr((size_t)low,
                                                      (size_t)(high - low))));
    }
    return EkoValue::nil_();
}

// 字典按 VM 顺序遍历的公开入口。生成的代码要遍历 map（range 的 kv 形式），
// 但不能直接碰 EkoValue 的内部布局 —— 以前那条生成代码写的是
// `__coll.mapPtr->forEachInVMOrder(...)`，于是 EkoValue 一改布局，生成器就跟着
// 一起编译不过。走这个函数，布局知识就留在本头文件里。
template <class F>
inline void eko_map_foreach(const EkoValue& m, F f) {
    if (m.isMap()) m.mapp()->forEachInVMOrder(f);
}

// 字典字段访问（成员表达式 m.k 内部使用）。
inline EkoValue eko_get(const EkoValue& m, const std::string& key) {
    if (m.isMap()) {
        if (const EkoValue* p = m.mapp()->find(key)) return *p;
        // M1 / G1：与 eko_index 的 MAP 分支同一条兜底 —— 字段读不到时
        // 问一次方法表，给出**绑定方法**而不是 nil。
        // VM 侧对应 op_get_field 里那一份（同样在 getProperty 未命中后兜底）。
        //
        // 为什么 `s.run` 与 `s["run"]` 要对得上：`Run()` 那条骨架
        // （设计模式计划 §5.1 模板方法）写的是 `self["Setup"]()`，而它的
        // 变体写 `self.Setup()`。两条都该工作，否则同一段逻辑换个访问
        // 形状就断，而断的方式是「静默返回 nil」——最坏的一种断法。
        return eko_method_value(m, key);
    }
    return EkoValue::nil_();
}

// 写入：a[i] = v / m[k] = v。
//
// **数组这一半必须与 VM 的 op_set_elem（VMOptimized.hpp:990 附近）逐条对齐**：
//   下标 < capacity → 原地写，若下标 >= length 顺带扩展 length，对象身份不变；
//   下标 >= capacity → 槽位不够，**造一个新对象**（槽位数为 slotsFor(index+1)），
//                     拷旧元素、写新元素、length = index+1，别名看不见这次写入。
// 返回值是「写入后的容器」：调用方（emitIndexAssignmentWrap）拿它回写变量名。
// 这正是 VM 那条 `registers[objReg] = newObj` + `STORE` 的对应物。
inline EkoValue eko_set(const EkoValue& c, const EkoValue& k, const EkoValue& v) {
    if (c.isVec()) {
        if (k.isNum()) {
            long long i = k.asInt();
            if (i >= 0) {
                EkoVec* vec = c.vecp();
                if ((size_t)i < vec->capacity()) {           // 槽内：原地，别名可见
                    vec->slots[(size_t)i] = v;
                    if ((size_t)i >= vec->length) vec->length = (size_t)i + 1;
                } else {                                      // 出槽：换对象，别名看不见
                    EkoVec* nv = new EkoVec();
                    nv->slots.resize(EkoVec::slotsFor((size_t)i + 1));
                    for (size_t j = 0; j < vec->length; ++j) nv->slots[j] = vec->slots[j];
                    nv->slots[(size_t)i] = v;
                    nv->length = (size_t)i + 1;
                    return EkoValue::vec(nv);
                }
            }
        }
        return c;
    } else if (c.isMap()) {
        c.mapp()->set(eko_to_string(k), v);
        // 返回**容器本身**，不是 v。调用方（assignIndexTarget / emitAssign）
        // 用 `doc = eko_set(doc, ...)` 回写目标：返回 v 会把 globalBag 这种
        // 全局 map 直接覆盖成刚写进去的整数，之后 len(globalBag) 恒为 0。
        // VM 的 op_set_elem 同样不返回被写值，这条以前靠「调用方丢弃返回值」
        // 侥幸没暴露，越界换对象路径一上来就把它揭穿了。
        return c;
    }
    return v;
}

inline EkoValue eko_len(const EkoValue& v) {
    // VM 的 op_len 返回 Value::fromInt(...)，所以这里也必须是 integer()
    if (v.isVec()) return EkoValue::integer((long long)v.vecp()->length);
    // VM 的 OP_LEN 对 MAP 返回 visibleCount()（= entry_count 减去 `__` 内建键），
    // 不是桶数、也不是裸的 entry_count —— 用 count() 会把 class 实例的
    // `__type` 也算成「用户放进去的一个东西」，和打印结果对不上。
    if (v.isMap()) return EkoValue::integer((long long)v.mapp()->visibleCount());
    if (v.isStr()) return EkoValue::integer((long long)v.asStr().size());
    return EkoValue::integer(0);
}

// cap 的语义（与 VM 的 op_cap / Compiler 的 cap 内建逐条一致，两边必须同步改）：
//   vec -> 已分配槽位数 = slots.size()（几何 slotsFor：n*2+4，预留余量可
//          观测 —— 这是 06 号报告 L1 的修复；以前 native 把 cap 映射成
//          eko_len，扩容后看不到预留容量）
//   str -> 字符串没有独立的容量概念，维持 len 的行为
//   其他（map / 非容器）-> 0，与 eko_len 的降级一致
//   注：chan 不在范围里 —— native 的 len(chan) 也返回 0（doc/audit-channel.md），
//   单边解冻 cap 会跟 len 出现两套口径。
inline EkoValue eko_cap(const EkoValue& v) {
    if (v.isVec()) return EkoValue::integer((long long)v.vecp()->capacity());
    if (v.isStr()) return EkoValue::integer((long long)v.asStr().size());
    return EkoValue::integer(0);
}

// `has` 就是 map 的成员判断。**对数组/字符串一律返回 false。**
//
// 曾经在这里给 vec 加了一条「下标在范围内就算命中」的分支，理由大概是
// 「让 has 对数组也能用」。但 VM 的 op_has（VMOptimized.hpp:1552）只认
// ObjectType::MAP，对别的类型一律 found=false，于是
//     print("has-on-slice:", has([1, 2], 1))
// VM 报 false、native 报 true —— 两个后端都能编译、都能跑，只有这一行的
// 结果不同，是最难查的那类差分分歧。test_has.eko 就是钉这条的。
//
// 数组要判断某元素在不在，用 indexOf 之类的独立内建，不要挪用 has。
inline EkoValue eko_has(const EkoValue& v, const EkoValue& key) {
    if (v.isMap()) return EkoValue::boolean_(v.mapp()->find(eko_to_string(key)) != nullptr);
    return EkoValue::boolean_(false);
}

// delete(m, k) -> bool：真摘掉这个键，返回是否删掉了。
//
// 与 VM 的 OP_MAP_DELETE 语义一致：非 map 一律 false，不崩。
// 必须映射 —— 名字原样吐进 C++ 会撞上 C++ 的 delete 运算符，
// 编译错误是 "type 'struct EkoValue' argument given to 'delete'"。
inline EkoValue eko_map_delete(const EkoValue& v, const EkoValue& key) {
    if (v.isMap()) return EkoValue::boolean_(v.mapp()->erase(eko_to_string(key)));
    return EkoValue::boolean_(false);
}

// ── 标准库内建：正则 / JSON（06 号报告 L14 / L15）───────────────────────
//
// 与 VM 侧 vm/VMOptimized.hpp 的 namespace eko_stdlib_vm 是**同一份语义的
// 两份实现**，逐条对齐（差分测试按 stdout 逐行比）：
//   · 实参非字符串 → 按 eko_to_string 转（与 VM 的 valueToString 同口径）；
//   · regex_match 整串匹配 / regex_search 任意位置 / regex_find 第一个
//     匹配子串（无匹配给 ""）/ regex_replace 全局替换，替换串支持
//     $1..$9 / $& 分组引用（std::regex format_default）；
//   · json_parse 吃严格 JSON（手写递归下降，不认注释 / 单引号 / 尾逗号 /
//     前导零），非法输入**报错**而不是给 nil；
//   · json_stringify 的对象键按字节序排序、跳过 __ 内建键、整值浮点补 .0。
//
// 零第三方依赖：正则 = C++ <regex>（ECMAScript 语法），JSON = 本节手写。
//
// 错误统一 EKO_THROW_RUNTIME("错误 [0:0]: " + 原因)：生成的 main()
// 里 catch (std::exception) 打 what() 后 return 1，与 VM 侧
// 「error_message + main.cpp 打 错误 [0:0]: <msg> + rc=1」逐字节同形。
// 不走 eko_panic —— 它的 what() 会多一个 "panic: " 前缀。
namespace eko_stdlib_native {

// 浮点 → JSON number 字面量，最短往返表示（0.1 → "0.1"）。算法与 VM 侧
// jsonNumber 逐行相同：两边跑同一段算法，文本必须逐字节一致。
inline std::string jsonNumber(double d) {
    if (!std::isfinite(d)) return "null";
    char buf[64];
    for (int prec = 1; prec <= 17; ++prec) {
        int n = std::snprintf(buf, sizeof buf, "%.*g", prec, d);
        std::string t(buf, n > 0 ? static_cast<size_t>(n) : 0);
        char* end = nullptr;
        double back = std::strtod(t.c_str(), &end);
        if (end && *end == '\0' && back == d) return t;
    }
    int n = std::snprintf(buf, sizeof buf, "%.*g", 17, d);
    return std::string(buf, n > 0 ? static_cast<size_t>(n) : 0);
}

// 字符串 → JSON 字符串字面量（含首尾引号）。非 ASCII 原样透传（UTF-8 进 UTF-8 出）。
inline void jsonQuote(std::string_view s, std::string& out) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
}

// 严格 JSON 的递归下降解析器，直接产出 EkoValue。失败 throw（带偏移与原因）。
struct JsonParser {
    const std::string& src;
    size_t pos = 0;
    static constexpr int kMaxDepth = 128;   // 防 C++ 栈溢出，与 VM 侧同值

    explicit JsonParser(const std::string& s) : src(s) {}

    [[noreturn]] void fail(const std::string& why) {
        EKO_THROW_RUNTIME(
            "json_parse: 非法 JSON（偏移 " + std::to_string(pos) +
            "）：" + why);
    }
    bool eof() const { return pos >= src.size(); }
    char peek() const { return src[pos]; }
    void skipWs() {
        while (pos < src.size()) {
            char c = src[pos];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') ++pos;
            else break;
        }
    }

    static void appendUtf8(std::string& out, unsigned cp) {
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    // 读恰好 4 位十六进制。不记错误（代理对探测失败要能回退）。
    bool hex4(unsigned& v) {
        v = 0;
        for (int k = 0; k < 4; ++k) {
            if (pos >= src.size()) return false;
            char c = src[pos++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<unsigned>(c - 'A' + 10);
            else return false;
        }
        return true;
    }

    // pos 指向 '"'。消费到闭合引号为止。
    std::string parseString() {
        ++pos;
        std::string out;
        while (true) {
            if (pos >= src.size()) fail("字符串没有收尾的引号");
            unsigned char c = static_cast<unsigned char>(src[pos]);
            if (c == '"') { ++pos; return out; }
            if (c < 0x20) fail("字符串里有未转义的控制字符");
            if (c != '\\') { out.push_back(static_cast<char>(c)); ++pos; continue; }
            ++pos;
            if (pos >= src.size()) fail("字符串在转义符处截断");
            char e = src[pos++];
            switch (e) {
                case '"':  out.push_back('"');  break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/');  break;
                case 'b':  out.push_back('\b'); break;
                case 'f':  out.push_back('\f'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                case 'u': {
                    unsigned hi = 0;
                    if (!hex4(hi)) fail("\\u 后面需要 4 位十六进制");
                    unsigned cp = hi;
                    if (hi >= 0xD800 && hi <= 0xDBFF) {
                        size_t save = pos;
                        if (pos + 1 < src.size() && src[pos] == '\\' && src[pos + 1] == 'u') {
                            pos += 2;
                            unsigned lo = 0;
                            if (hex4(lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                                cp = 0x10000u + ((hi - 0xD800u) << 10) + (lo - 0xDC00u);
                            } else {
                                pos = save;      // 不是有效低代理项，退回去
                                cp = 0xFFFD;     // 孤立代理项 → 替换字符
                            }
                        } else {
                            cp = 0xFFFD;
                        }
                    } else if (hi >= 0xDC00 && hi <= 0xDFFF) {
                        cp = 0xFFFD;
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default:
                    fail("不认识的转义符 \\" + std::string(1, e));
            }
        }
    }

    // pos 指向数字首字符。严格 JSON 数字语法；无小数点/指数的按 int 收
    // （超 int64 降级成浮点，不报错）。
    EkoValue parseNumber() {
        size_t start = pos;
        if (peek() == '-') ++pos;
        if (eof() || peek() < '0' || peek() > '9') fail("数字格式非法");
        if (peek() == '0') {
            ++pos;
            if (!eof() && peek() >= '0' && peek() <= '9') fail("数字有多余的前导零");
        } else {
            while (!eof() && peek() >= '0' && peek() <= '9') ++pos;
        }
        bool isFloat = false;
        if (!eof() && peek() == '.') {
            isFloat = true;
            ++pos;
            if (eof() || peek() < '0' || peek() > '9') fail("小数点后面需要数字");
            while (!eof() && peek() >= '0' && peek() <= '9') ++pos;
        }
        if (!eof() && (peek() == 'e' || peek() == 'E')) {
            isFloat = true;
            ++pos;
            if (!eof() && (peek() == '+' || peek() == '-')) ++pos;
            if (eof() || peek() < '0' || peek() > '9') fail("指数部分需要数字");
            while (!eof() && peek() >= '0' && peek() <= '9') ++pos;
        }
        std::string tok = src.substr(start, pos - start);
        if (!isFloat) {
            errno = 0;
            char* end = nullptr;
            long long iv = std::strtoll(tok.c_str(), &end, 10);
            if (errno != ERANGE && end && *end == '\0') return EkoValue::integer(iv);
            errno = 0;   // 溢出：落到下面按浮点收
        }
        char* end = nullptr;
        double dv = std::strtod(tok.c_str(), &end);
        if (!end || *end != '\0') fail("数字格式非法");
        return EkoValue::number(dv);
    }

    EkoValue parseValue(int depth) {
        if (depth > kMaxDepth) fail("嵌套层级超过 128 层（防栈溢出）");
        skipWs();
        if (eof()) fail("输入意外结束");
        char c = peek();
        if (c == '{') return parseObject(depth);
        if (c == '[') return parseArray(depth);
        if (c == '"') return EkoValue::string_(parseString());
        if (src.compare(pos, 4, "true") == 0)  { pos += 4; return EkoValue::boolean_(true); }
        if (src.compare(pos, 5, "false") == 0) { pos += 5; return EkoValue::boolean_(false); }
        if (src.compare(pos, 4, "null") == 0)  { pos += 4; return EkoValue::nil_(); }
        if (c == '-' || (c >= '0' && c <= '9')) return parseNumber();
        fail("此处不合法：值必须是对象 / 数组 / 字符串 / 数字 / true / false / null");
    }

    EkoValue parseArray(int depth) {
        ++pos;   // '['
        std::vector<EkoValue> elems;
        skipWs();
        if (!eof() && peek() == ']') { ++pos; }
        else {
            while (true) {
                elems.push_back(parseValue(depth + 1));
                skipWs();
                if (eof()) fail("数组没有收尾的 ]");
                if (peek() == ',') { ++pos; continue; }   // 尾逗号会在下一轮被拒
                if (peek() == ']') { ++pos; break; }
                fail("数组元素之间需要 , 或 ]");
            }
        }
        // 一次成型：length = n，capacity = slotsFor(n)（与 eko_vec_make 同几何）
        EkoVec* v = new EkoVec();
        v->slots.resize(EkoVec::slotsFor(elems.size()));
        for (size_t i = 0; i < elems.size(); ++i) v->slots[i] = elems[i];
        v->length = elems.size();
        return EkoValue::vec(v);
    }

    EkoValue parseObject(int depth) {
        ++pos;   // '{'
        EkoValue m = EkoValue::map(new EkoMap());
        skipWs();
        if (!eof() && peek() == '}') { ++pos; return m; }   // 空对象
        while (true) {
            skipWs();
            if (eof() || peek() != '"') fail("对象的键必须是双引号字符串");
            std::string key = parseString();
            skipWs();
            if (eof() || peek() != ':') fail("键后面需要 :");
            ++pos;
            EkoValue val = parseValue(depth + 1);
            // 同键重复出现：后者覆盖前者（与 EkoMap::set 一致）
            m.mapp()->set(key, val);
            skipWs();
            if (eof()) fail("对象没有收尾的 }");
            if (peek() == ',') { ++pos; continue; }
            if (peek() == '}') { ++pos; return m; }
            fail("对象成员之间需要 , 或 }");
        }
    }

    // 入口：整个输入必须恰好是一个 JSON 值。
    static EkoValue parse(const std::string& srcText) {
        JsonParser p(srcText);
        p.skipWs();
        if (p.eof())
            EKO_THROW_RUNTIME("json_parse: 输入是空的，需要一个 JSON 值");
        EkoValue out = p.parseValue(0);
        p.skipWs();
        if (!p.eof())
            EKO_THROW_RUNTIME(
                "json_parse: 非法 JSON（偏移 " + std::to_string(p.pos) +
                "）：值后面还有多余内容");
        return out;
    }
};

// EkoValue → JSON 文本。函数 / channel 等装不进去的类型 throw（VM 侧同名
// 函数是返回 false + err，这里统一 throw，由 eko_json_stringify 接住转译）。
inline void stringify(const EkoValue& v, std::string& out, int depth) {
    if (depth > 128)
        EKO_THROW_RUNTIME("json_stringify: 嵌套层级超过 128 层");
    if (v.isNil())  { out += "null"; return; }
    if (v.type() == EkoValue::T::BOOL) { out += (v.asBool() ? "true" : "false"); return; }
    if (v.isInt())  { out += std::to_string(v.i); return; }
    if (v.type() == EkoValue::T::NUM) {
        std::string t = jsonNumber(v.d);
        // 整值浮点补 ".0"：否则 2.0 往返一次就成了 int 2，类型悄悄漂
        if (t.find('.') == std::string::npos &&
            t.find('e') == std::string::npos &&
            t.find('E') == std::string::npos) {
            t += ".0";
        }
        out += t;
        return;
    }
    if (v.isStr()) { jsonQuote(v.asStr(), out); return; }
    if (v.isVec()) {
        const EkoVec* vec = v.vecp();
        out.push_back('[');
        for (size_t i = 0; i < vec->length; ++i) {
            if (i) out.push_back(',');
            stringify(vec->slots[i], out, depth + 1);
        }
        out.push_back(']');
        return;
    }
    if (v.isMap()) {
        // 键按字节序排序：MapObject/EkoMap 是桶链表，遍历顺序取决于哈希与
        // 插入序，不排序的话同一份数据在两个后端可能给出不同文本。
        std::vector<std::string> keys;
        v.mapp()->forEachInVMOrder([&](const std::string& k, const EkoValue&) {
            keys.push_back(k);   // forEachInVMOrder 已跳过 __ 内建键
        });
        std::sort(keys.begin(), keys.end());
        out.push_back('{');
        for (size_t i = 0; i < keys.size(); ++i) {
            if (i) out.push_back(',');
            jsonQuote(keys[i], out);
            out.push_back(':');
            const EkoValue* kv = v.mapp()->find(keys[i]);
            if (!kv) continue;   // 不可能：键刚从桶里取出来
            stringify(*kv, out, depth + 1);
        }
        out.push_back('}');
        return;
    }
    EKO_THROW_RUNTIME(
        "json_stringify: 不支持的值类型"
        "（只能序列化 nil / bool / int / float / string / array / map）");
}

}  // namespace eko_stdlib_native

// ── 六个内建，形状与 VM 侧 stdlibCall 一一对应 ──────────────────────────
//
// 名字映射在 backends/NativeBackend.hpp 的内建 else-if 链里。传错实参个数
// 会生成 eko_regex_match(a, b, c) 这种 C++ 编译错误，与 mathFns 同口径。

// regex_match(s, pat)：**整串**匹配（std::regex_match）。
inline EkoValue eko_regex_match(const EkoValue& s, const EkoValue& pat) {
    std::string subj = eko_to_string(s);
    std::string p = eko_to_string(pat);
    try {
        return EkoValue::boolean_(std::regex_match(subj, std::regex(p)));
    } catch (const std::regex_error& e) {
        EKO_THROW_RUNTIME("regex_match: 无效的正则表达式 \"" +
                                 p + "\": " + e.what());
    }
}

// regex_search(s, pat)：**任意位置**存在匹配。
inline EkoValue eko_regex_search(const EkoValue& s, const EkoValue& pat) {
    std::string subj = eko_to_string(s);
    std::string p = eko_to_string(pat);
    try {
        return EkoValue::boolean_(std::regex_search(subj, std::regex(p)));
    } catch (const std::regex_error& e) {
        EKO_THROW_RUNTIME("regex_search: 无效的正则表达式 \"" +
                                 p + "\": " + e.what());
    }
}

// regex_find(s, pat)：第一个匹配子串，无匹配给 ""。
inline EkoValue eko_regex_find(const EkoValue& s, const EkoValue& pat) {
    std::string subj = eko_to_string(s);
    std::string p = eko_to_string(pat);
    try {
        std::smatch m;
        if (std::regex_search(subj, m, std::regex(p)) && !m.empty())
            return EkoValue::string_(m[0].str());
        return EkoValue::string_("");
    } catch (const std::regex_error& e) {
        EKO_THROW_RUNTIME("regex_find: 无效的正则表达式 \"" +
                                 p + "\": " + e.what());
    }
}

// regex_replace(s, pat, rep)：全局替换，rep 支持 $1..$9 / $& 分组引用。
inline EkoValue eko_regex_replace(const EkoValue& s, const EkoValue& pat,
                                  const EkoValue& rep) {
    std::string subj = eko_to_string(s);
    std::string p = eko_to_string(pat);
    try {
        return EkoValue::string_(std::regex_replace(subj, std::regex(p),
                                                    eko_to_string(rep)));
    } catch (const std::regex_error& e) {
        EKO_THROW_RUNTIME("regex_replace: 无效的正则表达式 \"" +
                                 p + "\": " + e.what());
    }
}

// json_parse(s)：严格 JSON → eko 值。非法输入 throw（与 VM 的 runtime error
// 同形：main.cpp / 生成的 main() 都打一行 错误 [0:0]: ... 后 rc=1）。
inline EkoValue eko_json_parse(const EkoValue& s) {
    return eko_stdlib_native::JsonParser::parse(eko_to_string(s));
}

// json_stringify(v)：eko 值 → JSON 文本。
inline EkoValue eko_json_stringify(const EkoValue& v) {
    std::string out;
    eko_stdlib_native::stringify(v, out, 0);
    return EkoValue::string_(out);
}

// ── H5 字符串库 / H10 深拷贝 / M11 随机数 / M10 时间 ─────────────────────
//
// 名字映射在 backends/NativeBackend.hpp 的内建 else-if 链里。与 VM 侧
// eko_stdlib_vm/forms（interpreter/vm/VMOptimized.hpp）**逐字节一致**：
// 凡是算法，两边跑同一份代码文本（只差变量容器），差分测试逐行比。
//
// 通用约定（与 VM 侧 stdlibCall 开头 two lambda 的注释口径相同）：
//   · 字节语义；split 的空分隔符按 UTF-8 码点切（Go strings.Split 同款，
//     非法起始字节按 1 字节退）。
//   · 数值实参统一 asInt()（INT 直读 / FLOAT 向零截断 / 其它 0 —— 与 VM
//     的 toInt、本文件的 eko_substring 下标口径一致）。
//   · 非字符串的文本参数走 eko_to_string（print / string() 同口径）。

namespace eko_stdlib_native {

// StringObject::seqLenAt 的镜像（VM 不能 include 本头，这里独立实现同
// 逻辑；两边改任何一边都要同步另一边 —— 注释互指）。
inline uint32_t seqLenAt(const std::string& s, size_t i) {
    if (i >= s.size()) return 0;
    unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) return 1;
    if (c < 0xC0) return 0;
    uint32_t n = (c < 0xE0) ? 2 : (c < 0xF0) ? 3 : 4;
    if (i + n > s.size()) return 0;
    for (uint32_t k = 1; k < n; ++k) {
        if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return 0;
    }
    return n;
}

// ASCII 大小写（只转 A-Z / a-z，locale 无关）。
inline std::string asciiUpper(const std::string& s) {
    std::string out = s;
    for (auto& c : out)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return out;
}
inline std::string asciiLower(const std::string& s) {
    std::string out = s;
    for (auto& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

inline bool isTrimSpace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}
inline std::string trimStr(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && isTrimSpace(s[b])) ++b;
    while (e > b && isTrimSpace(s[e - 1])) --e;
    return s.substr(b, e - b);
}

// split(s, sep)：与 VM 侧 eko_stdlib_vm::splitStr 同语义（Go strings.Split
// 同口径，见那边注释）。
inline std::vector<std::string> splitStr(const std::string& s, const std::string& sep) {
    std::vector<std::string> out;
    if (sep.empty()) {
        if (s.empty()) return out;
        size_t i = 0;
        while (i < s.size()) {
            uint32_t n = seqLenAt(s, i);
            if (n == 0) n = 1;
            out.push_back(s.substr(i, n));
            i += n;
        }
        return out;
    }
    if (s.empty()) { out.push_back(std::string()); return out; }
    size_t pos = 0;
    while (true) {
        size_t hit = s.find(sep, pos);
        if (hit == std::string::npos) { out.push_back(s.substr(pos)); break; }
        out.push_back(s.substr(pos, hit - pos));
        pos = hit + sep.size();
    }
    return out;
}

inline std::string joinParts(const std::vector<std::string>& parts, const std::string& sep) {
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out += sep;
        out += parts[i];
    }
    return out;
}

// replace(s, old, new)：全部替换；old 为空整串原样返回。
inline std::string replaceAllStr(const std::string& s, const std::string& oldS,
                                 const std::string& newS) {
    if (oldS.empty()) return s;
    std::string out;
    size_t pos = 0;
    while (true) {
        size_t hit = s.find(oldS, pos);
        if (hit == std::string::npos) { out += s.substr(pos); break; }
        out += s.substr(pos, hit - pos);
        out += newS;
        pos = hit + oldS.size();
    }
    return out;
}

// substring(s, start, len)：字节下标，越界安全（start<0 / len<0 /
// start>=size 给 ""，末端截断）。
inline std::string substringStr(const std::string& s, long long start, long long len) {
    if (start < 0 || len < 0) return std::string();
    if (start >= static_cast<long long>(s.size())) return std::string();
    size_t b = static_cast<size_t>(start);
    size_t n = static_cast<size_t>(std::min<long long>(
        len, static_cast<long long>(s.size() - b)));
    return s.substr(b, n);
}

// H10 深拷贝本体，逐行对齐 VM 的 eko_stdlib_vm::deepCopyValue：数组/ 字典
// 递归拷；字符串（native 侧值类型，本来就寿短）与其它对象标量原样；环
// 用「路径指针集合」切断，深度 128 兜底。
inline EkoValue deepCopyEko(const EkoValue& v, std::unordered_set<const void*>& path,
                            int depth) {
    if (depth > 128) return v;
    if (v.isVec()) {
        const EkoVec* src = v.vecp();
        if (!path.insert(src).second) return v;   // 环：共享原引用
        EkoVec* nv = new EkoVec();
        nv->slots.resize(EkoVec::slotsFor(src->length));
        for (size_t i = 0; i < src->length; ++i)
            nv->slots[i] = deepCopyEko(src->slots[i], path, depth + 1);
        nv->length = src->length;
        path.erase(src);
        return EkoValue::vec(nv);
    }
    if (v.isMap()) {
        const EkoMap* src = v.mapp();
        if (!path.insert(src).second) return v;   // 环：共享原引用
        EkoValue n = EkoValue::map(new EkoMap());
        // 含 `__` 内建键一并拷（同 VM 侧：拷出来还是同一个类的实例；
        // 与 json_stringify 跳过它们不矛盾 —— 那是给人看，这是数据搬家）。
        for (const auto& b : src->buckets)
            for (const auto& kv : b)
                n.mapp()->set(kv.first, deepCopyEko(kv.second, path, depth + 1));
        path.erase(src);
        return n;
    }
    return v;
}

// M11：每线程一个引擎（与 VM 侧 eko_stdlib_vm::randEngine 同款理由：
// mt19937 的 operator() 不是 const，跨线程共享是 data race）。
inline std::mt19937& randEngine() {
    static thread_local std::mt19937 eng{std::random_device{}()};
    return eng;
}

}  // namespace eko_stdlib_native

// split(s, sep) -> array<string>。
inline EkoValue eko_split(const EkoValue& s, const EkoValue& sep) {
    auto parts = eko_stdlib_native::splitStr(eko_to_string(s), eko_to_string(sep));
    EkoVec* v = new EkoVec();
    v->slots.resize(EkoVec::slotsFor(parts.size()));
    for (size_t i = 0; i < parts.size(); ++i)
        v->slots[i] = EkoValue::string_(parts[i]);
    v->length = parts.size();
    return EkoValue::vec(v);
}

// join(arr, sep) -> string。真数组（可能空）逐元素 eko_to_string；
// 空数组给 ""。非字符串非数组把值文本化成一个元素（join(5, "-") = "5"）。
inline EkoValue eko_join_arr(const EkoValue& arr, const EkoValue& sep) {
    std::vector<std::string> parts;
    bool isArr = false;
    if (arr.isStr()) {
        parts.push_back(std::string(arr.asStr()));   // join("abc", "-") → "abc"
    } else if (arr.isVec()) {
        isArr = true;
        const EkoVec* v = arr.vecp();
        for (size_t i = 0; i < v->length; ++i)
            parts.push_back(eko_to_string(v->slots[i]));
    }
    if (!isArr && parts.empty()) parts.push_back(eko_to_string(arr));
    return EkoValue::string_(eko_stdlib_native::joinParts(parts, eko_to_string(sep)));
}

// replace(s, old, new)：全部替换。
inline EkoValue eko_replace(const EkoValue& s, const EkoValue& oldV, const EkoValue& newV) {
    return EkoValue::string_(eko_stdlib_native::replaceAllStr(
        eko_to_string(s), eko_to_string(oldV), eko_to_string(newV)));
}

// trim(s)。
inline EkoValue eko_trim(const EkoValue& s) {
    return EkoValue::string_(eko_stdlib_native::trimStr(eko_to_string(s)));
}

// contains(s, sub) -> bool（空 sub 恒真）。命名 eko_contains：
inline EkoValue eko_contains(const EkoValue& s, const EkoValue& sub) {
    return EkoValue::boolean_(
        eko_to_string(s).find(eko_to_string(sub)) != std::string::npos);
}

// indexOf(s, sub) -> int：字节下标，找不到 -1（空 sub 给 0）。
inline EkoValue eko_index_of(const EkoValue& s, const EkoValue& sub) {
    size_t hit = eko_to_string(s).find(eko_to_string(sub));
    return EkoValue::integer(hit == std::string::npos ? -1 : static_cast<long long>(hit));
}

// toUpper / toLower：只转 ASCII（见 VM 侧同注释）。
inline EkoValue eko_to_upper(const EkoValue& s) {
    return EkoValue::string_(eko_stdlib_native::asciiUpper(eko_to_string(s)));
}
inline EkoValue eko_to_lower(const EkoValue& s) {
    return EkoValue::string_(eko_stdlib_native::asciiLower(eko_to_string(s)));
}

// startsWith / endsWith -> bool（空前缀/后缀恒真）。
inline EkoValue eko_starts_with(const EkoValue& s, const EkoValue& p) {
    std::string sub = eko_to_string(s), pre = eko_to_string(p);
    return EkoValue::boolean_(sub.size() >= pre.size() &&
                              sub.compare(0, pre.size(), pre) == 0);
}
inline EkoValue eko_ends_with(const EkoValue& s, const EkoValue& p) {
    std::string sub = eko_to_string(s), suf = eko_to_string(p);
    return EkoValue::boolean_(sub.size() >= suf.size() &&
                              sub.compare(sub.size() - suf.size(), suf.size(), suf) == 0);
}

// parseInt(s) -> int：与 int(s) 同口径（std::stoll 前缀解析，失败/空给 0）。
inline EkoValue eko_parse_int(const EkoValue& s) {
    long long v = 0;
    try { v = std::stoll(std::string(eko_to_string(s))); } catch (...) {}
    return EkoValue::integer(v);
}

// parseFloat(s) -> float：与 float64(s) 同口径（std::stod，失败/空给 0.0）。
inline EkoValue eko_parse_float(const EkoValue& s) {
    double d = 0.0;
    try { d = std::stod(std::string(eko_to_string(s))); } catch (...) {}
    return EkoValue::number(d);
}

// substring(s, start, len)：数值下标。start/len 吃 asInt 口径—— 与 VM 侧
// stdlibCall 里 numLL(a1)/numLL(a2)（toInt）一致：INT 直读、FLOAT 截断、
// 其它 0；负值与越界给 ""。
inline EkoValue eko_substring(const EkoValue& s, const EkoValue& startV,
                              const EkoValue& lenV) {
    return EkoValue::string_(eko_stdlib_native::substringStr(
        eko_to_string(s), startV.asInt(), lenV.asInt()));
}

// copy(v) -> 深拷贝。
inline EkoValue eko_deep_copy(const EkoValue& v) {
    std::unordered_set<const void*> path;
    return eko_stdlib_native::deepCopyEko(v, path, 0);
}

// rand(n) -> int，[0, n)；n<=0 给 0（含非数值 asInt() 给 0 的情形）。
inline EkoValue eko_rand(const EkoValue& nV) {
    long long n = nV.asInt();
    if (n <= 0) return EkoValue::integer(0);
    if (n > 9007199254740992LL) n = 9007199254740992LL;   // 防御：分布宽度上限
    std::uniform_int_distribution<long long> dist(0, n - 1);
    return EkoValue::integer(dist(eko_stdlib_native::randEngine()));
}

// now() -> int：Unix 秒。两后端同用 <ctime> 的 time(nullptr)，返回值只差
// 各自进程启动到执行点的自然间隔；测试只断言量级。
inline EkoValue eko_now() {
    return EkoValue::integer(static_cast<long long>(std::time(nullptr)));
}

// ── 集合 / 文件 I/O（2026-11-04）────────────────────────────────────────
// 与 VM 侧 VMOptimized::stdlibCall 的同名分支逐条对齐。
//   sort(arr)              -> 新数组，升序；全数值按数值，否则按字符串
//   readFile(path)         -> 文件内容；失败给 nil
//   writeFile(path, s)     -> bool
//   appendFile(path, s)    -> bool
//   exists(path)           -> bool
inline EkoValue eko_sort(const EkoValue& v) {
    if (!v.isVec()) return EkoValue::nil_();
    const EkoVec* src = v.vecp();
    std::vector<EkoValue> elems(src->slots.begin(), src->slots.begin() + src->length);
    bool allNum = true;
    for (const auto& x : elems)
        if (!x.isNum()) { allNum = false; break; }
    std::stable_sort(elems.begin(), elems.end(),
        [allNum](const EkoValue& a, const EkoValue& b) {
            if (allNum) return a.asNum() < b.asNum();
            return eko_to_string(a) < eko_to_string(b);
        });
    EkoVec* dst = new EkoVec();
    dst->length = elems.size();
    dst->slots.assign(EkoVec::slotsFor(elems.size()), EkoValue::nil_());
    for (size_t i = 0; i < elems.size(); ++i) dst->slots[i] = elems[i];
    return EkoValue::vec(dst);
}

inline EkoValue eko_read_file(const EkoValue& p) {
    std::string path = eko_to_string(p);
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return EkoValue::nil_();
    std::string s;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
    std::fclose(f);
    return EkoValue::string_(s);
}

inline EkoValue eko_write_file(const EkoValue& p, const EkoValue& c) {
    std::string path = eko_to_string(p);
    std::string data = eko_to_string(c);
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return EkoValue::boolean_(false);
    size_t n = std::fwrite(data.data(), 1, data.size(), f);
    std::fclose(f);
    return EkoValue::boolean_(n == data.size());
}

inline EkoValue eko_append_file(const EkoValue& p, const EkoValue& c) {
    std::string path = eko_to_string(p);
    std::string data = eko_to_string(c);
    std::FILE* f = std::fopen(path.c_str(), "ab");
    if (!f) return EkoValue::boolean_(false);
    size_t n = std::fwrite(data.data(), 1, data.size(), f);
    std::fclose(f);
    return EkoValue::boolean_(n == data.size());
}

inline EkoValue eko_exists(const EkoValue& p) {
    std::string path = eko_to_string(p);
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return EkoValue::boolean_(false);
    std::fclose(f);
    return EkoValue::boolean_(true);
}

// ---- 方法分派（class 方法）----
//
// 与 VM 侧同名机制一一对应：编译器把 `class C { func M(self, ...) }` 展开成
// 全局函数 `C_M`，并把 `C::M -> C_M` 记进一张表；`x.M(a)` 在**运行期**按
// 接收者的 `__type` 查这张表。
//
// 为什么要运行期：调用点只知道 `x` 是个表达式，编译器无从判断它是哪个类的
// 实例。类名在数据里（`__type`），所以查表只能等运行期 —— 这也正是多态本身。
//
// 这里用 `std::function` 而不是函数指针：生成代码那边要为每个方法配一个
// adapter（把 vector<EkoValue> 拆成具名参数），lambda 写起来短得多。

// 方法表：type + name -> 实现。type 是 `__type` 的值，也是内建类型的名字
// （"map" / "array" / "string" / ...），后者让 `class string { }` 也能用。
inline std::vector<std::pair<std::string, std::function<EkoValue(
    const EkoValue&, const std::vector<EkoValue>&)>>>& eko_method_registry() {
    static std::vector<std::pair<std::string, std::function<EkoValue(
        const EkoValue&, const std::vector<EkoValue>&)>>> reg;
    return reg;
}

inline void eko_register_method(const char* type, const char* name,
                                std::function<EkoValue(const EkoValue&,
                                                      const std::vector<EkoValue>&)> fn) {
    eko_method_registry().push_back({std::string(type) + "::" + name, std::move(fn)});
}

// 方法分派用的类型标签：map 上的 `__type` 优先，否则用固有类型名。
// 与 VM 的 dispatchTypeTag（core/Object.hpp）同规则。
inline std::string eko_dispatch_tag(const EkoValue& v) {
    if (v.isMap()) {
        if (EkoValue* t = v.mapp()->find("__type")) {
            if (t->isStr()) return std::string(t->asStr());
        }
        return "map";
    }
    if (v.isVec()) return "array";
    if (v.isStr()) return "string";
    if (v.isChan()) return "chan";
    if (v.type() == EkoValue::T::NIL)  return "nil";
    if (v.type() == EkoValue::T::BOOL) return "bool";
    if (v.type() == EkoValue::T::INT)  return "int";
    return "float";   // T::NUM（浮点）
}

// 造一个 class 实例：空 map + 保留键 `__type`。
// 与 VM 的 OP_MAKE_TYPE 完全同构 —— 构造器是零参的，语言里没有带参构造器。
inline EkoValue eko_make_type(const char* type) {
    EkoMap* m = new EkoMap();
    m->set("__type", EkoValue::string_(type));
    return EkoValue::map(m);
}

inline EkoValue eko_method_call(const EkoValue& recv, const char* name,
                                const std::vector<EkoValue>& args) {
    const std::string key = eko_dispatch_tag(recv) + "::" + name;
    for (const auto& kv : eko_method_registry()) {
        if (kv.first == key) return kv.second(recv, args);
    }
    // 找不到就明确报错。绝不静默返回 nil —— 静默会让「方法名拼错」退化成
    // 「调用返回 nil」，正是方法要消除的那类痛点。
    //
    // 置展开标记：VM 侧这里是 `running = false; return 0`，不展开也不跑 defer；
    // native 抛异常必然展开，不置位就会让 defer 跑起来，与 VM 不一致。
    // 详见 eko_panicking()。
    eko_panicking() = true;
    EKO_THROW_RUNTIME("no method '" + std::string(name) + "' on type '" +
                             eko_dispatch_tag(recv) + "'");
}

// ── libm 数学函数 ────────────────────────────────────────────────────────
// 一律返回 T::NUM（double），对齐 VM 侧 op_native1/2 里的 Value::fromFloat。
//
// 刻意**不做**「整数值的 double 降级成 INT」：语言里 2.0 和 2 的类型身份
// 是有语义的（见下面 eko_div 的 int/float 分支），降级会让 sqrt(4) 变成
// 整数 2，进而 2 / 2 结果从 1.0 变 1。打印上看不出来（eko_print_impl 的
// T::NUM 分支会去掉 .0），所以这个错误在 print 型测试里是隐形的。
//
// abs/min/max/clamp/sign/floor/ceil/trunc/round **不在这里**：它们是
// prelude.hpp 里的 eko 源码函数，返回 int（floor(-1.5) 要 -2 而不是
// -1.0）。放进本表会被 isBuiltinName 抢先命中、把 prelude 版本架空，
// 改变既有程序的语义。两侧同名函数的分工是刻意的，不要合并。
//
// 定义域外不抛异常也不报 error —— 语言没有 error 通道（eko_int 里的
// try/catch 注释讲的就是这件事），直接产出 NaN / -Inf 交给 eko_print_impl。
inline EkoValue eko_sqrt (const EkoValue& x) { return EkoValue::number(std::sqrt (x.asNum())); }
inline EkoValue eko_exp  (const EkoValue& x) { return EkoValue::number(std::exp  (x.asNum())); }
inline EkoValue eko_log  (const EkoValue& x) { return EkoValue::number(std::log  (x.asNum())); }
inline EkoValue eko_log2 (const EkoValue& x) { return EkoValue::number(std::log2 (x.asNum())); }
inline EkoValue eko_log10(const EkoValue& x) { return EkoValue::number(std::log10(x.asNum())); }
inline EkoValue eko_sin  (const EkoValue& x) { return EkoValue::number(std::sin  (x.asNum())); }
inline EkoValue eko_cos  (const EkoValue& x) { return EkoValue::number(std::cos  (x.asNum())); }
inline EkoValue eko_tan  (const EkoValue& x) { return EkoValue::number(std::tan  (x.asNum())); }
inline EkoValue eko_asin (const EkoValue& x) { return EkoValue::number(std::asin (x.asNum())); }
inline EkoValue eko_acos (const EkoValue& x) { return EkoValue::number(std::acos (x.asNum())); }
inline EkoValue eko_atan (const EkoValue& x) { return EkoValue::number(std::atan (x.asNum())); }
inline EkoValue eko_sinh (const EkoValue& x) { return EkoValue::number(std::sinh (x.asNum())); }
inline EkoValue eko_cosh (const EkoValue& x) { return EkoValue::number(std::cosh (x.asNum())); }
inline EkoValue eko_tanh (const EkoValue& x) { return EkoValue::number(std::tanh (x.asNum())); }
inline EkoValue eko_cbrt (const EkoValue& x) { return EkoValue::number(std::cbrt (x.asNum())); }

inline EkoValue eko_pow  (const EkoValue& a, const EkoValue& b) { return EkoValue::number(std::pow  (a.asNum(), b.asNum())); }
inline EkoValue eko_atan2(const EkoValue& y, const EkoValue& x) { return EkoValue::number(std::atan2(y.asNum(), x.asNum())); }
inline EkoValue eko_hypot(const EkoValue& a, const EkoValue& b) { return EkoValue::number(std::hypot(a.asNum(), b.asNum())); }

inline EkoValue eko_fmod(const EkoValue& a, const EkoValue& b) {
    // 浮点取余。`%` 在任一侧是 float 时也走 std::fmod（见 eko_mod），
    // 两个整数的 `%` 才是整数取余。
    // fmod(x, 0) 按 C 语义给 NaN（不是 0）：格式化走 %.6g，两端都打 `nan`。
    return EkoValue::number(std::fmod(a.asNum(), b.asNum()));
}

// ── 协程运行时（go / yield / tasks）────────────────────────────────
//
// 模型：**可弹性伸缩的** OS 线程池 + FIFO 任务队列。`go f(x)` 把「调用 f(x)」
// 包成一个 std::function 入队并立即返回，主流程继续往下走。
//
// 为什么必须是真并发，不能是「延迟到 main 末尾顺序跑」：test_net.eko 里是
//     go serve(l)      // serve 阻塞在 accept()
//     go client(p)     // client 负责 dial 过去
// 顺序执行会让 serve 永远卡在 accept()，client 根本没机会被调用 —— 死锁。
// VM 侧靠的是「任务阻塞 fd 而不是线程」，native 没有可挂起的栈，只能真开线程。
//
// 池为什么要**弹性**。原来的池是定死的 `max(2, hardware_concurrency())`，理由是
// 「OS 线程默认 8MB 栈，几千个 go 就把地址空间吃光了」。但 `accept`/`recv` 是
// **真阻塞**的系统调用，一个阻塞就占住一条线程，而这条线程什么都干不了。
// 挂起的任务数一旦超过池大小，排在后面的任务就永远等不到 worker：
// 实测（8 核、池=8）先 go 8 个各阻塞在一个 accept 上的协程，再 go 一个 client，
//     输出只有 `main done`，client 那行直接丢，进程耗掉 join 的 5s 超时。
// **这是死锁，不是吞吐下降。** 两个约束必须同时满足：
//   - 上界是常数（否则回到「一个 go 一个线程」的地址空间问题）；
//   - 阻塞型任务数超过上界时不能干等（否则就是上面那个死锁）。
// 所以：启动建 `max(2, cpu)` 条，之后由看门狗在「队列有活儿却长时间没人开工」时
// 按需加线程，加到 `cpu × 4` 封顶，**只涨不缩**。
//
// 为什么不缩：想缩的条件无非是「现在不需要这么多线程了」，但那要求所有 worker
// 都空闲，而**所有 worker 都空闲就意味着队列空且 outstanding == 0**，此时它们
// 走的是 `eko_worker_loop` 的「收工退出」分支，根本到不了任何缩容判断。
// 反过来，池还活着（还有长跑任务）就说明需求还在，缩回去只会让下一次突发重新
// 经历一遍扩容。实测按「全员空闲」缩容永远停在差一条 —— 那是不可达条件。
// 保留扩出来的线程代价很小：`cpu × 4` 条线程的**保留**栈地址空间是有界的
// （8MB × 32 = 256MB 虚拟，不提交物理页），而它是常数，这正是要的保证。
//
// 这仍然没有让阻塞调用「不占线程」——它照样占，只是不再能把池**打满**。
// 真正对齐 VM（挂起而不是阻塞）需要把被调函数体改成可恢复的纤程，那是
// NativeBackend 的结构性改动，见 docs/语言技术文档.md §6.5。
//
// 跨线程传值为什么安全：EkoValue 是 trivially copyable、无析构函数、堆对象
// 一律不回收（见本文件开头的约定）。所以按值捕获不可能 double-free，也不
// 可能 use-after-free —— 捕获动作只是拷 16 字节。最坏情况是两个任务同时
// 改同一个容器，那是语言级的数据竞争，与 VM 侧的情况完全一致（VM 同样没有
// 数据竞争检测，Scheduler.hpp 文件头也是这么写的）。
struct EkoScheduler {
    std::mutex              m;
    std::condition_variable cv;   // worker 用
    std::condition_variable wcv;  // 看门狗专用。**不能与 worker 共用 cv**：
                                  // eko_go 用的是 notify_one（只唤醒一个等待者），
                                  // 而等待者有 N 个 worker + 1 个看门狗，谁被唤醒
                                  // 是不指定的 —— 唤醒看门狗等于谁也没唤醒。
                                  // 看门狗的谓词恒为 false，被误唤醒也只是白白
                                  // 检查一次然后接着等，但 worker 就少了一次唤醒。
    std::deque<std::function<void()>> queue;
    long long outstanding = 0;   // 已入队但尚未跑完
    long long alive      = 0;   // 活着的 worker 数（含弹性扩出来的；不含看门狗）
    long long idle       = 0;   // 当前手里没活的 worker 数
    long long base       = 0;   // 启动时建的 worker 数
    long long maxw       = 0;   // 扩容的硬上界
    std::chrono::steady_clock::time_point last_start;  // 最近一次「任务开工」的时刻
    bool started = false;
    bool stopping = false;        // eko_join_all 收工后置位，看门狗据此退出
    std::thread watchdog;         // 唯一的非 detach 线程，join_all 里 join
};

inline EkoScheduler& eko_sched() {
    static EkoScheduler s;
    return s;
}

static const int EKO_STALL_MS = 200;          // 队列有活儿却这么久没人开工 = 全员被占

inline void eko_worker_loop(EkoScheduler& s);

// 起一个 worker。**一律 detach**：`std::thread` 的析构函数在 joinable 时会
// `std::terminate`，而「worker 自己 join 自己」是死锁 —— 想缩容的那个 worker
// 没法把自己从等待表里摘出去、同时让别人来 join 它。改成全部 detach、用
// `alive` 计数同步，`eko_join_all` 等的就是 `outstanding==0 && alive==0`。
inline void eko_spawn_worker_locked(EkoScheduler& s) {
    ++s.alive;
    ++s.idle;                    // 新 worker 先算 idle：它还没持有任何 job
    std::thread th(eko_worker_loop, std::ref(s));
    th.detach();
}

// 看门狗：判断「池被占满」的**唯一可靠信号是时间**。
//
// 试过在 `eko_go` 里判「队列非空 && 没有空闲 worker 就加线程」，有竞态：
// `idle` 把「正躺在 cv.wait 里、马上就要醒来取任务的 worker」也算成空闲，
// 所以那一刻通常不扩容；等它们真被阻塞型调用占住时，已经没有任何人再检查队列。
// 实测 8 个 sleep + 1 个探针，探针要等 1208ms（前 8 个全结束）才开始跑。
//
// 改成记「最近一次任务开工的时刻」：队列非空、且已经 EKO_STALL_MS 没有任何
// 任务开始跑 —— 说明现有 worker 一个都动不了，这时加线程。加完立刻重置
// last_start，所以「16 个任务挤 8 个 worker」这种正常排队不会误触发
// （那 8 个 worker 一直在开工，last_start 一直在刷新），只有真的全卡住才会。
inline void eko_watchdog_loop(EkoScheduler& s) {
    for (;;) {
        std::unique_lock<std::mutex> lk(s.m);
        s.wcv.wait_for(lk, std::chrono::milliseconds(EKO_STALL_MS), [&s]{
            return s.stopping;
        });
        if (s.stopping) return;
#ifdef EKO_WATCHDOG_DEBUG
        fprintf(stderr, "[wd] queue=%zu alive=%lld idle_for=%lldms\n",
                s.queue.size(), s.alive,
                (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - s.last_start).count());
#endif
        if (s.queue.empty() || s.alive >= s.maxw) continue;
        long long idle_ms = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - s.last_start).count();
        if (idle_ms < EKO_STALL_MS) continue;
        // 加多少条？停滞得越久，说明被占住的 worker 越多，按停滞时长成比例加，
        // 而不是每 tick 死板地加一条 —— 后者要让 N 个 client 挤过去就得等
        // N × EKO_STALL_MS（实测 8 个 client 用了 1.6s）。同时用队列长度封顶，
        // 免得为 1 个任务也扩出一片线程。
        long long want = idle_ms / EKO_STALL_MS;
        if (want < 1) want = 1;
        if (want > (long long)s.queue.size()) want = (long long)s.queue.size();
        if (s.alive + want > s.maxw) want = s.maxw - s.alive;
        for (long long i = 0; i < want; ++i) eko_spawn_worker_locked(s);
        // **不重置 last_start**：重置了就退化成「每 tick 加一条」。不重置的话下一
        // 个 tick 的 want 会随停滞时长一起变大，扩容是加速而不是线性的。worker
        // 取走任务时会自己刷新 last_start，所以不会失控 —— 队列长度封顶兜底。
    }
}

inline void eko_worker_loop(EkoScheduler& s) {
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock<std::mutex> lk(s.m);
            s.cv.wait(lk, [&s]{ return !s.queue.empty() || s.outstanding == 0; });
            if (s.queue.empty()) {                    // 队列空且没有在途任务 → 收工
                --s.idle; --s.alive;
                if (s.alive == 0) s.cv.notify_all();
                return;
            }
            job = std::move(s.queue.front());
            s.queue.pop_front();
            --s.idle;                                 // 持有 job，不再算空闲
            s.last_start = std::chrono::steady_clock::now();
        }
        job();
        {
            std::lock_guard<std::mutex> lk(s.m);
            --s.outstanding;
            ++s.idle;
            if (s.outstanding == 0 && s.queue.empty()) s.cv.notify_all();
        }
    }
}

// 首次 go 时才真正建池：不用 go 的程序（绝大多数）不会付出建线程的代价。
//
// 允许「关掉再开」：`join_all` 干净收工（outstanding 和 alive 都归零）时会把
// started 复位，于是之后再来一个 go 会重新开池。原实现不这么做，`join_all`
// 之后池是永久死的：started 还是 true 所以不再建线程，workers 又已经清空，
// 新任务进队列后永远没人取 —— 表现是「go 静默不执行、也没任何报错」。
inline void eko_sched_start_locked(EkoScheduler& s) {
    if (s.started) return;
    s.started = true;
    s.stopping = false;
    s.last_start = std::chrono::steady_clock::now();
    unsigned n = std::thread::hardware_concurrency();
    if (n < 2) n = 2;
    s.base = (long long)n;
    s.maxw = (long long)n * 4;   // 留 4 倍余量给阻塞型任务，仍是常数上界
    for (long long i = 0; i < s.base; ++i) eko_spawn_worker_locked(s);
    s.watchdog = std::thread(eko_watchdog_loop, std::ref(s));
}

inline void eko_go(std::function<void()> fn) {
    eko_has_go() = true;
    EkoScheduler& s = eko_sched();
    std::lock_guard<std::mutex> lk(s.m);
    eko_sched_start_locked(s);
    s.queue.push_back(std::move(fn));
    ++s.outstanding;
    s.cv.notify_one();
}

// main 返回前 drain 全部任务，然后停池。不 drain 的话进程会在协程跑到一半
// 时直接退出，表现是「输出少一半」—— 这正是旧的 detach 实现的老毛病。
//
// 等的是 `outstanding == 0 && alive == 0`：前者是任务跑完，后者是 worker 全部
// 自行退出（谓词 `!queue.empty() || outstanding == 0` 保证它们会立刻醒来退出）。
// **超时后不无限等**：VM 的 waitAllDone 同样有 5s 上限，卡死的协程会把整个程序
// 挂住，对测试套件来说是灾难。有了弹性池之后这 5s 正常路径不该被撞到 —— 真撞上
// 说明有协程死锁在某个非 socket 的阻塞点上，超时后照样返回让主流程收尾。
#if defined(EKO_NO_THREADS)
// 程序里没有 `go`：没有任何任务需要 drain，连调度器都不用构造。
inline void eko_join_all(int = 0) {}
#else
inline void eko_join_all(int timeout_ms = 5000) {
    // 一次 go 都没有：连调度器都不构造（省 ~1.2ms 启动开销）。
    if (!eko_has_go()) return;
    EkoScheduler& s = eko_sched();
    std::thread wd;
    {
        std::unique_lock<std::mutex> lk(s.m);
        if (!s.started) return;      // 一次 go 都没有：连池都没建
        bool clean = s.cv.wait_for(lk, std::chrono::milliseconds(timeout_ms), [&s]{
            return s.outstanding == 0 && s.alive == 0;
        });
        // 收工：叫醒看门狗让它自己退出，再在锁外 join 它。
        s.stopping = true;
        s.cv.notify_all();
        s.wcv.notify_all();
        // 只有**干净**收工才允许重新开池。超时路径下还有在途任务（worker 是
        // detach 的，还会继续跑并递减 outstanding），这时复位 started 会让新池
        // 和旧任务共用一套计数，outstanding 会被算成负数。
        if (clean) s.started = false;
        wd = std::move(s.watchdog);
    }
    if (wd.joinable()) wd.join();
}
#endif  // EKO_NO_THREADS

// 内建 yield：调度点。对齐 VM 的 op_go 的 OP_YIELD —— 让出 worker。
inline EkoValue eko_yield() {
    std::this_thread::yield();
    return EkoValue::integer(0);
}

// 内建 tasks()：当前还没跑完的协程数。
inline EkoValue eko_tasks() {
    EkoScheduler& s = eko_sched();
    std::lock_guard<std::mutex> lk(s.m);
    return EkoValue::integer(s.outstanding);
}

// ===== socket I/O =====
#ifdef _WIN32
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #pragma comment(lib, "ws2_32.lib")
  typedef SOCKET eko_sock_t;
  static const eko_sock_t EKO_INVALID_SOCK = INVALID_SOCKET;
  inline void eko_sock_closefd(eko_sock_t s) { closesocket(s); }
#else
  #include <sys/socket.h>
  #include <netinet/in.h>
  #include <netinet/tcp.h>
  #include <arpa/inet.h>
  #include <unistd.h>
  #include <cerrno>
  typedef int eko_sock_t;
  static const eko_sock_t EKO_INVALID_SOCK = -1;
  inline void eko_sock_closefd(eko_sock_t s) { ::close(s); }
#endif

inline bool eko_net_init() {
#ifdef _WIN32
    static bool ok = [] {
        WSADATA wsa;
        return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    }();
    return ok;
#else
    return true;
#endif
}

inline EkoValue eko_sock_handle(eko_sock_t s) { return EkoValue::integer((long long)s); }
inline eko_sock_t eko_sock_of(const EkoValue& v) { return (eko_sock_t)v.asInt(); }
inline EkoValue eko_sock_fail() { return EkoValue::integer(-1); }

inline EkoValue eko_listen(const EkoValue& hostV, const EkoValue& portV) {
    if (!eko_net_init()) return eko_sock_fail();
    std::string host = hostV.isStr() ? std::string(hostV.asStr()) : "127.0.0.1";
    int port = (int)portV.asInt();
    eko_sock_t s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == EKO_INVALID_SOCK) return eko_sock_fail();
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    if (host.empty() || host == "0.0.0.0") addr.sin_addr.s_addr = INADDR_ANY;
    else if (inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        eko_sock_closefd(s);
        return eko_sock_fail();
    }
    if (::bind(s, (sockaddr*)&addr, sizeof(addr)) != 0) { eko_sock_closefd(s); return eko_sock_fail(); }
    if (::listen(s, 64) != 0) { eko_sock_closefd(s); return eko_sock_fail(); }
    return eko_sock_handle(s);
}

inline EkoValue eko_port(const EkoValue& fdV) {
    sockaddr_in addr{};
    socklen_t len = sizeof(addr);
    if (getsockname(eko_sock_of(fdV), (sockaddr*)&addr, &len) != 0) return eko_sock_fail();
    return EkoValue::integer((long long)ntohs(addr.sin_port));
}

inline EkoValue eko_dial(const EkoValue& hostV, const EkoValue& portV) {
    if (!eko_net_init()) return eko_sock_fail();
    std::string host = hostV.isStr() ? std::string(hostV.asStr()) : "127.0.0.1";
    int port = (int)portV.asInt();
    eko_sock_t s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == EKO_INVALID_SOCK) return eko_sock_fail();
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        eko_sock_closefd(s);
        return eko_sock_fail();
    }
    if (::connect(s, (sockaddr*)&addr, sizeof(addr)) != 0) {
        eko_sock_closefd(s);
        return eko_sock_fail();
    }
    return eko_sock_handle(s);
}

inline EkoValue eko_accept(const EkoValue& fdV) {
    sockaddr_storage peer{};
    socklen_t plen = sizeof(peer);
    eko_sock_t c = ::accept(eko_sock_of(fdV), (sockaddr*)&peer, &plen);
    if (c == EKO_INVALID_SOCK) return eko_sock_fail();
    return eko_sock_handle(c);
}

inline EkoValue eko_recv(const EkoValue& fdV) {
    char buf[4096];
    int n = (int)::recv(eko_sock_of(fdV), buf, sizeof(buf), 0);
    if (n <= 0) return EkoValue::string_("");
    return EkoValue::string_(std::string(buf, (size_t)n));
}

inline EkoValue eko_send(const EkoValue& fdV, const EkoValue& dataV) {
    std::string data = dataV.isStr() ? std::string(dataV.asStr()) : eko_to_string(dataV);
    size_t sent = 0;
    while (sent < data.size()) {
        int n = (int)::send(eko_sock_of(fdV), data.data() + sent,
                            (int)(data.size() - sent), 0);
        if (n <= 0) return EkoValue::nil_();
        sent += (size_t)n;
    }
    return EkoValue::nil_();
}

inline EkoValue eko_close(const EkoValue& fdV) {
    eko_sock_t s = eko_sock_of(fdV);
    if (s != EKO_INVALID_SOCK) eko_sock_closefd(s);
    return EkoValue::nil_();
}

// 语言层 `close(c)` 的统一入口：按值类型在 channel 与 socket 之间分派。
// 放在 socket 段之后（eko_close 已定义），生成的代码对 close(x) 一律调它。
inline EkoValue eko_close_any(const EkoValue& v) {
    if (v.isChan()) return eko_chan_close(v);
    return eko_close(v);
}