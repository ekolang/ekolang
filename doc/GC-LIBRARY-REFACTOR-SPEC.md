# ekolang 技术转换规格书:GC 库化 + C++ 替代能力

> **版本 1.1**  基线 `ai/20260930-204257-struct-chan-audit` = `be191d0`(第一轮成果已落盘)
> 编写方:调度方(未参与实现)  日期 2026-09-30
> 本文档所有数字、行号、代码片段均来自实测读取,**不含推测**。推测处明确标注"待验证"。
>
> ---
>
> ## v1.1 修订摘要(2026-09-30 22:50)
>
> 第一轮 10 条线全部交付后,实测推翻了 v1.0 的若干处断言。本版逐条改写。
>
> | # | v1.0 的问题 | 处置 |
> |---|---|---|
> | 1 | §4.2「指针高 16 位全零」 | **事实错误**,实测低 16 位 >99.9% 非 0。改为按对齐量出的 bit 余量论证 |
> | 2 | §4.2「94 条 opcode 性能全部退化」 | **数字错**(实为 100 条)+ **表述错**(退化不均匀:主循环 +8%,调用帧 +35%) |
> | 3 | §5.2 `IGC` 缺「对象登记」方法 | **规格漏洞**。两条线独立撞上同一堵墙。已补 `registerObjectLocked` |
> | 4 | §5.6 漏了 `drainMark` 与对齐两项判据 | 已补 |
> | 5 | §5.6「native 逐例一致」被当成内存模型一致 | **结论强度被高估**。native 实为独立 `new`,布局不一致。已降级表述 |
> | 6 | 附带发现:`BytecodeFile.hpp` 把 `int64` 常量截断成 u32,缓存默认开启 | **新 P0**,见 §4.2 末。降级 P1 但影响所有「测试通过」结论的强度 |
>
> **v1.0 的 §2(现状事实)、§4.1/§4.3、§5.1/§5.3/§5.4/§5.5、§6-§7、§10 未被推翻,继续有效。**

---

## 0. 目标与非目标

### 0.1 目标

**G1. GC 降级为可替换的 GC 库。** 内存管理策略从"编译期固定"变成"运行期可选",
使 ekolang 能承接 C++ 代码迁移对内存确定性的需求。

**G2. 具备替代 C++ 的最低编译期保障。** C++ 迁移的最大阻力不是语法,是编译期能否报错。
本规格定义达到该门槛的最低条件。

### 0.2 非目标(本轮不做,明确排除)

| 排除项 | 理由 |
|---|---|
| IR → codegen 接线 | 独立大工程,与 GC 库化无耦合。IR 目前是旁路可视化 |
| 移除协程/NetPoller | 那是 Go 范式遗产,不是 C++ 替代的必要条件 |
| 重写 `SemanticAnalyzer` 为完整推导 | 拆成独立里程碑 M4,本轮只做"错误显式化" |
| native 后端 AOT 化 GC 集成 | M1 只覆盖 VM 路径,native 见 §9 |
| 性能优化 | 本轮全部以"行为不变"为第一约束 |

---

## 1. 现状事实基线

### 1.1 测试与可信度(实测)

```
python test\run_all_expected.py
  → 73 cases: 73 passed / 0 failed (vm)
```

但通过率不等于正确性。`test/.expected-audit.md` 的四层分层:

| 层级 | 数量 | 通过是否有意义 |
|---|---|---|
| L1 独立算出可证明 | **38** | 是(本次 +28,新增 254 条独立复算断言) |
| L2 规范条款可判定 | **13** | 是 |
| L3 依赖实现细节 | **22** | **否** |
| L4 已污染 | 0 可证明 | — |

**硬约束:本轮任何改动后,`73 passed / 0 failed` 必须保持,且不得修改任何 `.expected`
来让它变绿。** L3 那 22 个用例不是免检区 —— 改 GC 不得让它们的输出发生未解释的变化。

### 1.2 三个已确认的 P0(本轮必须顺带处理或明确记录)

来自 `doc/backend-diff-results.md` §7:

**P0-1 `panic()` 在 native 侧编译失败。**
```
--- VM ---
错误 [0:0]: panic: boom          rc=1
--- NATIVE ---
pan.gen.cpp:91:5: error: 'panic' was not declared in this scope
```
`NativeBackend.hpp` 与 `eko_runtime.h` 中 `panic` 各命中 0 处。
文档 `docs/语言技术文档.md:542` 声称可用。**与 G2 直接冲突:文档承诺的能力在后端不存在。**

**P0-2 除零静默返回 0。**
```eko
a := 1 / 0     →  0
b := 1 % 0     →  0
```
VM 与 native 输出**逐字节相同**,差分工具判"一致"。
C++ 中整数除零是 UB。**C++ 迁移者第一天就会踩,且不会有任何提示。** 这是 G2 的硬拦路虎。

**P0-3 golden 可被脚本覆盖。**
`test/gen_expected.py` / `mkexpected.py` 能把任意 `.expected` 覆盖成当前输出。
**这使"73 passed"在流程上可被伪造。** 本轮所有验证必须说明用的是哪条命令。

### 1.3 已知的既有技术债(`docs/语言技术文档.md` §12)

| # | 内容 | 与本轮关系 |
|---|---|---|
| 1 | 源码被词法化两次 | 无关 |
| 2 | `VM.hpp` 与 `VMOptimized.hpp` 行为不一致,`VM.hpp` CLI 不可达 | **相关** —— 两条 GC 路径必须同时改 |
| 3 | 打印格式三处实现 | 无关 |
| 4 | IR 无执行后端 | 排除 |
| 5 | 数组/map `==` 是指针比较 | **相关** —— GC 库化后对象可移动,指针比较语义会更错 |
| 7 | golden 轴分四类 | 已在用 |

### 1.4 四个带 UTF-8 BOM 的文件(实测)

```
\interpreter\runtime\Task.hpp
\interpreter\vm\VMOptimized.hpp
\test\rt_selftest.cpp
\tools\ekofmt\ekofmt.cpp
```

**M0 必须先清掉。** `VMOptimized.hpp` 是本轮要改最多的文件,
BOM 会影响首行签名与预处理行为。这不是本轮产出的问题,是既有欠账。

---

## 2. 架构现状:为什么 GC 现在"降不了级"

### 2.1 GC 交互面统计(实测 grep)

| 文件 | 命中数 |
|---|---|
| `interpreter/vm/GC.hpp` | 35 |
| `interpreter/vm/VMOptimized.hpp` | **18** |
| `interpreter/vm/VM.hpp` | **11** |
| `interpreter/core/Object.hpp` | 10 |
| `interpreter/Interpreter.hpp` | 3 |

### 2.2 三处结构性耦合(这是"不能降级"的真正原因)

**耦合 1:VM 直接调用 GC 的私有标记原语。**

`VMOptimized.hpp` 注册的 root tracer:
```cpp
// L479
gc.setRootTracer([this](GarbageCollector& g) {
    for (auto& kv : globals)   g.markValue(kv.second);
    for (Value& v : constants) g.markValue(v);
    if (cur)     markTaskValues(*cur);
    if (t != cur) markTaskValues(*t);
});
// L495
void markTaskValues(eko::EkoTask& t) {
    for (Value& v : t.reg_window) g.markValue(v);
    for (Value& v : t.loc_stack)  g.markValue(v);
}
```

`markValue()` 是 public,但它内部会 `drainMark()`。注释(`GC.hpp`)明确说:

> 公开 API 的契约是"把 val 可达的对象全标记掉",所以这里必须自己把工作栈排空
> —— 外部(root_tracer 回调、VM.hpp)逐个调 markValue,没人会在外面再调一次 drainMark()。

**这是把 GC 的内部算法契约泄漏给了 VM。** 换 GC 实现时,新实现必须复刻"每次 markValue 立即排空"
这个语义,否则 VM 的根遍历会漏标记。

**耦合 2:对象工厂函数直接依赖 GC 具体类型。**

`GC.hpp` 尾部为三类对象各写了 `create(..., GarbageCollector* gc)` 重载:
```cpp
inline StringObject* StringObject::create(const char* str, uint32_t len, GarbageCollector* gc) {
    size_t total = sizeof(StringObject) + len + 1;
    char* mem = static_cast<char*>(gc->allocateRaw(total));
    ...
    gc->registerObject(obj);
    return obj;
}
```
`Object.hpp:38` 只能前向声明 `class GarbageCollector`,因为要循环包含。
**结果:GC 的具体类名写进了 Object 层。** 换 GC 库必须改 `Object.hpp`。

**耦合 3:VM 直接注册对象到 GC 链表,且这个注册点极易重复。**

`VMOptimized.hpp:527 / 543 / 2484 / 2494` 四处直接调 `gc.registerObject(...)`。
而同文件 L2021-2029 有一段警告:

> 注意:**不要**在这里再调 gc.registerObject(arr)。
> `ArrayObject::create(cap, &gc)`(GC.hpp:301)内部已经
> [注册过]。这里再调一次是**重复注册**,而 registerObject(GC.hpp:270)是头插:
> 后果是 GC sweep(GC.hpp:220)遍历时对同一块内存 `delete[]` 两次。

**这说明"谁负责注册对象"这个责任在当前设计里是不清晰的** —— 已经发生过一次踩坑,
现在靠注释防它。GC 库化必须把这件事变成类型系统保证,而不是靠人记。

### 2.3 `Value` 的布局问题(分代/移动 GC 的拦路虎)

`interpreter/core/Value.hpp` 全文 109 行,核心是:
```cpp
struct Value {
    ValueType type;
    union {
        int64_t as_int;
        double  as_float;
        void*   as_object;      // ← 裸指针,无标记位,无类型信息
        bool    as_bool;
    };
};
```

`as_object` 是**无标记的 `void*`**。GC 靠 `Object::next` 链表遍历对象,不是靠指针本身。

`Object` 头(`Object.hpp:47`):
```cpp
struct Object {
    ObjectType type;
    uint8_t marked;     // ← 标记位在对象头上,不在指针上
    uint32_t size;
    Object* next;
};
```

**后果:**
- **分代 GC(generational):** 指针上没有 young/old 标记位,无法做写屏障。只能退化为每次全堆标记。
- **移动式 GC(compacting / mark-compact):** 对象搬家后**所有 `Value.as_object` 都变成悬垂指针**。
  当前 `sweep()` 明确写着 `delete[] (char*)obj` —— 即**原地释放,从不移动**。
  这条路是通的,没有隐藏的移动逻辑。但也意味着"移动 GC"是**未来能力**,不是现状。
- **对象大小 `size` 存在对象头里:** 任何不知道 `Object` 布局的分配器都无法正确回收。

**设计决策(已在 §5 展开):`Value` 必须加标记位。**

### 2.4 `sweep()` 用裸 `delete[]`,这会锁死分配器

```cpp
inline void GarbageCollector::sweep() {
    Object** ptr = &objects_head;
    while (*ptr) {
        Object* obj = *ptr;
        if (obj->marked) { obj->marked = 0; ptr = &obj->next; }
        else {
            *ptr = obj->next;
            size_t objSize = obj->size > 0 ? obj->size : sizeof(Object);
            ...
            char* mem = reinterpret_cast<char*>(obj);
            delete[] mem;              // ← 直接调用全局 operator delete[]
        }
    }
}
```

**`GarbageCollector` 假设了"对象是 `new char[]` 分配的"。** 换成 arena、内存池、
或者任何批量分配的分配器,这一行就会崩。**这是 GC 库化必须拆掉的最硬的假设。**

### 2.5 `ArrayObject` 的 capacity 策略与对象身份绑定

`Object.hpp` 注释里一段重要记录:

> 而 GC 把对象指针直接当分配基址(sweep 里 `delete[] (char*)obj`),
> 没有基址边表,所以「搬移元素、原地扩容」在当前 GC 下做不到,只能换个对象
> —— 那又会让 `q = p; p[3] = 4` 之后 q 看不到这次写入,和界内写入(原地、别名可见)自相矛盾。
> 于是这里预分配 `capacity = length*2 + 4` 的槽位。

**这段注释说明:对象身份可见性(aliasing)是硬需求,而它直接依赖"对象不搬家"。**
如果将来要移动式 GC,这段逻辑必须重新设计。

---

## 3. 方案选择与理由

### 3.1 决策一:GC 库边界 → **选 B(布局可换)**

**A 方案:** 只做分配器+回收器可换,对象布局固定。
**B 方案:** 布局也可换(GC 决定对象头、标记位、能否搬动)。**← 采用**

| 判据 | A | B |
|---|---|---|
| 实现成本 | 低(接口 8 个方法) | **高(要动 `Value` 和所有 opcode)** |
| 支持分代 GC | ✗ 指针无标记位 | ✓ |
| 支持移动 GC | ✗ 根要更新 | ✓(配合转发指针) |
| 支持 arena / 内存池 | 部分 | ✓ |
| 能否换第三方 GC(如 Boehm) | ✗ 布局不兼容 | ✓ |

**选 B 的理由:目标是替代 C++。** 替代 C++ 的用户群体里,
相当一部分是**游戏/图形/嵌入式**背景 —— 这些场景正是"要能换内存策略"的客群。
A 方案能换的实现只有"标记-扫除的一个变种",对目标客群价值有限。

**但 B 方案的代价必须正视:改 `Value` 是全局改动。** `Value` 被 94 条 opcode 全部触碰。
本轮用**向后兼容的方式**做(见 §4.2),保证 opcode 层零改动。

### 3.2 决策二:类型推导目标 → **选 C(强类型核心 + 动态扩展区)**

**A 渐进 / B 静态优先 / C 混合** ← 采用

**理由:**
- C++ 迁移者需要编译期保障,所以核心必须强类型。
- 但 ekolang 已有大量动态特性(map 做 class 实例、`__type` 做类型标签、
  容器异构),全静态会是重写。
- 所以:**核心类型(数值/字符串/容器/函数签名)推导;`any` 作为显式逃逸出口。**

**本轮只做 M4 的第一步(错误显式化),完整推导不在这轮。** 见 §7 M4。

### 3.3 决策三:GC 选择接口的形状

`IAllocator` 与 `IGC` **分离**,理由:
- `IAllocator` 只管内存(分配/释放/大小),不关心对象图。
- `IGC` 管可达性(根注册/标记/回收),依赖 `IAllocator`。
- 这样 arena + 手动生命周期(无 GC)只需要实现 `IAllocator`,成本极低。
- 而"不回收"策略 = `IGC` 空实现 + `IAllocator` 用 arena,**几十行代码**。

---

## 4. M0:地基准备(前置,必须先做)

### 4.1 清除 UTF-8 BOM

**文件(实测 4 个):**
```
interpreter/runtime/Task.hpp
interpreter/vm/VMOptimized.hpp
test/rt_selftest.cpp
tools/ekofmt/ekofmt.cpp
```

**要求:** 去掉 BOM,**不改动文件任何其他字节**。改完必须:
- `git diff --stat` 显示只有 1 行删除(首行)或 0 行(如果 diff 工具忽略)
- 重新编译通过
- `73 passed / 0 failed`

**独立提交,不与 M1 混。**

### 4.2 `Value` 标记位:向后兼容的设计

**目标:** 让 `Value` 携带 GC 元数据,而**不改动任何 opcode 源码**。

**方案:** 用 `as_object` 的**低位**做标记。
```cpp
struct Value {
    ValueType type;
    union {
        int64_t as_int;
        double  as_float;
        void*   as_object;   // 低位复用:bit0=标记,bit1=forwarded,高位=真实地址
        bool    as_bool;
    };
};
```

**为什么用低位而不是加字段:**
- 加字段会让 `sizeof(Value)` 从 16 涨到 24(对齐,+50%)。
- 低位标记是 HotSpot JVM 的做法。

> ### ⚠ 4.2 勘误(v1.1,2026-09-30 22:50)
>
> **本节 v1.0 的论证有两处事实错误,已由 M0-B 实测推翻。**
> 数据源:`doc/verify-value-markbit-preconditions.md`(28 KB,实测非推测)。
> **v1.0 那两句话是错的,不要照抄:**
>
> | v1.0 原文 | 实测 | 性质 |
> |---|---|---|
> | 「64 位指针只用低 48 位,高 16 位全零」 | **不成立**。低 16 位在 >99.9% 样本里**非 0** | 事实错误 |
> | 「94 条 opcode 的性能**全部**退化」 | opcode 实为 **100** 条;退化**不均匀**:主循环 +8%,调用帧路径 +35% | 数字错 + 表述错 |
>
> **方案本身仍然成立,但成立的理由完全不同 —— 见下面的「修正后的论证」。**

**修正后的论证(基于实测,不是经验断言):**

低位标记能不能用,只取决于一件事:**对齐能空出几个 bit。**
标记方案需要 **2 bit**(bit0=marked,bit1=forwarded)。

| 实测项 | 结果 | 出处 |
|---|---|---|
| `alignof` | `Value`/`Object` 及全部 8 个对象子类型**均为 8** | `probe_layout.cpp`,`static_assert` 通过 |
| `alignof(ArenaAllocator)` 返回指针的 GCD | **0x10 = 4 bit 可用** | 需 2 bit,**余量 2 bit** |
| 同上,修复前 | 0x08 = 只有 3 bit 可用 | `ArenaAllocator::dataOffset()` 与 `return blk->data` 自相矛盾,**已于 21:07:16 修复,复测 GCD=0x10** |

**结论:需 2 bit,有 4 bit,方案可行。**
**但前提从「≥8 对齐」收紧为「分配器必须保证 ≥16 字节对齐」。**
`IAllocator` 必须把这个写进契约 —— 违反它的分配器会**静默**吃掉一个 bit,
等到第三个 GC 实现真的用 forwarded 位时才炸。

**硬约束(v1.1):**
1. `IAllocator` 契约新增:**返回指针必须 16 字节对齐**。`alloc` 内加 `static_assert` 或运行期断言。
2. 任何新分配器上线前,必须跑一遍 GCD 检查(M0-B 的 `probe` 可复用)。
3. **不得**再出现「指针低几位恒为 0」这类经验断言。要多少 bit,量出来。

**兼容层:** 提供 `Value::rawPtr()` / `Value::fromRawPtr()` 包装所有位运算。
所有 `val.getObject()` / `val.as_object` 的用法改为包装后的访问器。
**这一层是全部兼容性的来源,不能省。**

> ### 🚨 勘误附带发现的一个新 P0(不在原规格范围内)
>
> `BytecodeFile.hpp:162` 写 u32 / `:238` 读 u32,**把 `int64` 常量截断成 32 位**。
> 后果:同一源文件**第 1 次与第 3 次运行结果不同** —— `5000000000` 变成 `705032704`。
> **字节码缓存默认开启。**
>
> 这意味着:**在启用缓存的机器上,同一个 `.eko` 连跑两次可能给出不同答案,
> 而 `run_all_expected.py` 只跑一次。** 本轮所有「74/74 通过」的结论都受此影响。
> 已降级为 P1,**必须在下个里程碑修,且修之前不得把「测试通过」当作行为正确的证据。**

### 4.3 建立"行为不变"验证基线

M0 完成、任何 GC 改动开始之前,必须有一份**可比对的基线**:

**要求:**
```
python test\run_all_expected.py          # 73 passed / 0 failed
python test\diff_backends.py             # VM vs native 逐例
python tools\ci_check.py                # 新增的门禁(见 §6)
```

**基线数据落盘到 `build/m0-baseline/`,后续每个里程碑都要和它比对。**
不要只比"通过/失败",要比**输出内容**。

---

## 5. M1:GC 接口抽象(核心里程碑)

### 5.1 `IAllocator` 接口

**新文件:`interpreter/core/IAllocator.hpp`**

```cpp
class IAllocator {
public:
    virtual ~IAllocator() = default;
    virtual void* alloc(size_t size) = 0;
    virtual void  free(void* ptr, size_t size) = 0;
    virtual size_t bytesAllocated() const = 0;
    virtual size_t liveBytes() const = 0;
    virtual void  collectIfNeeded() {}        // 触发一次回收(无 GC 时空实现)
};
```

**要求:**
- `alloc` 失败时**抛 `OutOfMemoryError`**(复用 `GC.hpp` 现有类型,不要新造)。
- **不返回 nullptr。** 让 OOM 走异常路径,和现状一致。

### 5.2 `IGC` 接口

**新文件:`interpreter/core/IGC.hpp`**

```cpp
class IGC : public IAllocator {
public:
    // 根注册
    virtual void addRoot(Value* root) = 0;
    virtual void removeRoot(Value* root) = 0;
    virtual void addRootRange(Value* base, size_t count) = 0;
    virtual void removeRootRange(Value* base) = 0;
    virtual void setRootTracer(std::function<void(IGC&)> tracer) = 0;

    // 对象登记 —— v1.0 漏了这一条,M1-C 与 M1-D 各自独立撞上同一个洞
    //
    // v1.0 的接口只有「根注册」,没有「对象登记」。后果是
    // ObjectFactory.hpp 需要把刚构造好的对象挂进存活链表,却无方法可调,
    // 而 IGC 的 10 个调用点全在 VM 侧根遍历里,谁都没触发这条路径。
    // **两条线各自发现了同一个缺口** —— 这是规格漏洞,不是实现失误。
    //
    // 已由 M1-C 补入(名字保留 registerObjectLocked,待 M1-A 复核):
    virtual void registerObjectLocked(void* obj) = 0;

    // 标记(供 root tracer 回调使用)
    virtual void markValue(Value& val) = 0;

    // 回收
    virtual void collect() = 0;
    virtual void setThreshold(size_t bytes) = 0;

    // OOM 控制
    virtual void setMaxHeap(size_t bytes) = 0;
    virtual size_t maxHeap() const = 0;
    virtual void setCollectOnOOM(bool enable) = 0;

    // 统计
    struct Stats { size_t bytes_allocated, bytes_freed, objects_alive, gc_count; };
    virtual const Stats& stats() const = 0;
};
```

### 5.3 关键:解决 §2.2 的耦合 1(标记语义泄漏)

**这是 M1 最难的部分,必须显式设计。**

现状:VM 的 root tracer 逐个调 `markValue()`,而 `markValue` 内部立即 `drainMark()`。
`GC.hpp` 的注释把这当成契约公开了。

**两种解法,选 A:**

**解法 A(推荐):`markValue` 只入标记,`drainMark` 由 GC 内部在 collect 末尾统一做。**
- 需要改 `VMOptimized.hpp:479-498` 的 tracer 和 `markTaskValues`,
  去掉对"立即排空"的依赖。
- 契约变成:`markValue` 可重复调用、可在任意时机调用,`collect()` 负责收敛。
- **这更符合所有 GC 的惯例,也让换实现变得可能。**

**解法 B:保留立即排空语义,把它写进 `IGC` 文档契约。**
- 改动小,但**新实现必须复刻这个反直觉语义**,分代 GC 很难照做(入队young而不drain是正常的)。

**要求:实施者必须选一个并说明理由。不允许含糊过去。**

### 5.4 关键:解决 §2.2 的耦合 2(对象工厂依赖 GC 具体类)

**改法:**
1. `Object.hpp` 前向声明改为 `class IGC;`(不再是 `GarbageCollector`)。
2. `GC.hpp` 尾部的三个 `create(..., GarbageCollector* gc)` 重载,
   签名改为 `create(..., IGC* gc)`,实现移入新文件 `interpreter/core/ObjectFactory.hpp`。
3. 顺带把 `VMOptimized.hpp:2021-2029` 那个"不要重复 registerObject"的注释**变成结构保证**:
   工厂函数内部完成注册,VM 侧不再有 `registerObject` 调用点。

**目标状态:`VMOptimized.hpp` 里 `registerObject` 出现 0 次。**
这条是可验证的硬指标。

### 5.5 关键:解决 §2.4(sweep 的裸 delete[])

**新文件:`interpreter/core/HeapGC.hpp`**,把现有 `GarbageCollector` 整体搬进去,
`allocateRaw` / `deallocateRaw` 改为调用 `IAllocator` 而非 `new char[]` / `delete[]`。

**要求:**
- 现有 `GarbageCollector` 的**全部行为逐字保留**:
  - `next_gc_threshold = bytes_allocated * 2`,下限 `DEFAULT_THRESHOLD`(1MB)
  - `ensureCapacity` 的受控 OOM 流程(先 collect 再判)
  - `mark_stack` 显式工作栈(注释里记录了递归会爆栈的历史:10 万层嵌套数组
    撑爆 1MB 线程栈 → `0xC00000FD`,且一个字都没打就死了)
  - `expandMarked` 只标记 `ARRAY` / `MAP` / `CLOSURE` 三类,`default: break`
- **不要顺手优化。** 这轮只改分配器出口,不改算法。

### 5.6 M1 完成判据 —— v1.1 修订

**当前实测状态(`be191d0`,2026-09-30 22:47):**

```
[✅] grep -c "GarbageCollector" Object.hpp           == 0
[✅] grep -c "GarbageCollector" ObjectFactory.hpp   == 0
[✅] grep -c "new char\["   HeapGC.hpp               == 0
[✅] grep -c "delete\[\]"   HeapGC.hpp               == 0
[✅] alignof 全部 8 类型 == 8(实测,非断言)
[✅] 74 passed / 0 failed
[❌] grep -c "registerObject" VMOptimized.hpp       == 4 实调用点(目标 0)
        L575 / L591 / L2532 / L2542 —— 需等 GC 成员改成 IGC* 才能收敛
[❌] --gc=none  可用                                        ← 当前唯一瓶颈
        VMOptimized.hpp:98 与 VM.hpp 的 GC 成员仍按值声明为 GarbageCollector
[ ] diff_backends.py: VM vs native 逐例一致
[ ] check-encoding.ps1 exit 0
```

**v1.1 补两条硬指标(v1.0 漏了):**

```
[ ] HeapGC.hpp 里 markValue() 不含 drainMark()  ← 与 IGC.hpp 契约对齐(当前是 B,契约写 A)
[ ] 所有 IAllocator 实现返回指针 GCD == 0x10    ← §4.2 新契约,≥16 字节对齐
```

> **`diff_backends.py` 那一项现在必须重新审视。**
> `doc/native-memory-model-audit.md` 实测结论:native 走**独立 `new`**,零 GC、零根注册,
> 两侧对象布局**不一致**(`Value` 与 `EkoValue` 字段顺序相反,枚举第 3/4 项语义错位,
> native 连 `marked` 字段都没有)。`sizeof` 都是 16 字节 —— **这恰恰是最容易得出
> 「一致」错误结论的一项。**
> 所以那项判据的准确表述是:**「stdout 逐例一致」,不是「内存模型一致」。**
> **native 侧的 GC 库化是独立工程,不在本规格范围。**
```

---

## 6. M2:内存策略变成运行期选项

### 6.1 新增 CLI 参数

```
--gc=<strategy>      mark-sweep(默认) | none
--gc-arena-size=N    arena 初始块大小,字节,默认 16MB
```

### 6.2 `NoneGC`:不回收 + arena

**新文件:`interpreter/core/ArenaAllocator.hpp` + `NoneGC.hpp`**

实现要点:
- `ArenaAllocator` 链式大块分配,块内指针碰撞分配,**不回收单块**。
- `NoneGC` 复用 `HeapGC` 的对象链表与注册逻辑,但 `collect()` 只更新统计不释放。
- **风险:全部 73 个用例必须还能跑完。** 已知有 `gc_oom.eko`(10 万层嵌套)这类压力用例,
  arena 无回收会显著吃内存。**该用例在 `--gc=none` 下可能 OOM —— 这是预期行为,
  但必须明确记录,不能当作"没修好"。**

### 6.3 语言级显式内存管理(为 C++ 迁移准备)

**新增语法(本轮只写规格与原型,不实现编译器前端):**

```
using r := acquire(alloc(), 1024)   // 块结束自动释放
defer release(r)                      // 确定性释放
```

**设计约束:**
- 必须能**绕过 GC 根追踪**(不进 `markValue` 遍历),否则和 GC 混用会出悬垂。
- 与现有 `defer` 语义(Go 语义 LIFO、实参在 defer 语句处求值)**必须对齐,不能有两套 defer**。

### 6.4 M2 完成判据

```
[ ] --gc=mark-sweep 与 M0 基线逐字节相同
[ ] --gc=none 跑通,内存占用有实测数据
[ ] --gc=arena 跑通
[ ] 非法策略名给出清晰错误,不是崩溃
[ ] 73 passed / 0 failed(两个策略各一次)
```

---

## 7. M3 / M4:C++ 替代能力

### 7.1 M3:把已确认的 P0 变成编译期错误

**P0-2(除零)必须在编译期拦住。** 这是 C++ 迁移的最低门槛。

```
1 / 0        →  编译错误 E0001: 除数为字面量 0
a := b; 1/a  →  运行时错误(动态除数无法静态判定)
```

**要求:**
- 静态可判定的除零 → 编译期错误。
- 动态除零 → 运行时错误,**不允许静默返回 0**。
- VM 与 native 两侧错误信息一致(用同一套错误码)。
- **这是一处行为变更,`/ 0` 的历史输出会变。**
  必须检查 L3 那 22 个用例里有没有依赖旧行为的 —— 有的话要逐个判定是"该改"还是"文档缺失"。

**P0-1(panic native 未实现)本轮处理方式:**
二选一,必须明确决定:
- (a) 在 `eko_runtime.h` 实现 `panic`,让 native 与 VM 一致;
- (b) 在 `NativeBackend` 里对 `panic` 做编译期报错,和 `recover` 一致,
  并**改文档 `语言技术文档.md:542`** 删掉"可用"的说法。

**倾向 (a)**,因为文档已经承诺了。选 (b) 就必须改文档,不能留一个假的可用声明。

### 7.2 M4:类型推导(本轮只做第一步)

**本轮范围(可交付):**
建立类型检查的**框架**,并至少能拦住一类错误,证明框架可用。

**要求:**
- 新文件 `interpreter/compiler/TypeChecker.hpp`
- 至少实现:变量/字段的**类型标注求值**与**函数签名检查**。
- 报错必须带**行号 + 列号 + 期望/实际类型**。
- 不允许静默通过。

**明确不在本轮:** 完整类型推导、泛型、接口重载解析。
那些是 M5+ 的事,写进 `docs/语言技术文档.md` §13 的后续技术工作。

### 7.3 M3+M4 完成判据

```
[ ] 1/0 编译期报错,错误信息带行号
[ ] 动态除零运行时报错,不再是 0
[ ] 同一个除零 .eko 在 VM 和 native 两侧报错一致
[ ] 73 passed / 0 failed(除零用例若有,按上面规则逐个判定)
[ ] 类型检查能拦下至少一类真实错误,且有测试用例
[ ] 文档 542 行的声明与实现一致(P0-1 已决)
```

---

## 8. native 后端(AOT)与 GC 库化的关系

**这一节容易被忽略,但它决定了 M1 的抽象是否真的成立。**

现状(`docs/语言技术文档.md` §1.2.1 + `NativeBackend.hpp` 120764 B):
native 走 **AST → C++**,`eko_runtime.h`(67240 B)是一份独立的 C++ 运行时。

**关键问题:`eko_runtime.h` 里的对象分配走的是 GC 还是 `new`?**

- 如果走 GC,那 M1 改接口后**必须同步改 `eko_runtime.h`**,否则两侧分叉。
- 如果走 `new`(不复用 VM 的 GC),那 `NativeBackend` 生成的 C++ 代码
  **内存模型和 VM 不一致**,`diff_backends.py` 的"0 分叉"结论就存疑
  —— 因为它测的是 stdout 一致,不是内存模型一致。

**M1 实施者必须先回答这个问题,并写进 `doc/` 文档。** 这是一个前置调研任务,
工作量不大但结论影响 M1 的完整性。

---

## 9. 里程碑依赖与并行策略

```
M0 (BOM + Value标记位 + 基线)     ← 单线,必须最先,其它全部等它
   │
   ├── M1 (IGC/IAllocator + HeapGC + ObjectFactory)   ← 核心,2-3 人可并行切文件
   │      └── M2 (--gc 选项 + arena + NoneGC)
   │
   └── M3 (P0 显式化: 除零/panic)   ← 可与 M1 并行,不同文件
          └── M4 (类型检查框架)      ← 依赖 M3 的错误基础设施
```

**文件所有权(防止并发覆盖 —— 历史上已发生多次):**

| 里程碑 | 独占文件 | 可并行者 |
|---|---|---|
| M0 | `Value.hpp`, 4 个 BOM 文件 | 无(必须最先) |
| M1 | `IAllocator.hpp` `IGC.hpp` `HeapGC.hpp` `ObjectFactory.hpp` `Object.hpp` | 接口/实现/工厂切 3 人 |
| M1 | `VMOptimized.hpp` `VM.hpp` | **单线**,两个 VM 必须同步改 |
| M2 | `ArenaAllocator.hpp` `NoneGC.hpp` `main.cpp` | 单线 |
| M3 | `SemanticAnalyzer.hpp` `Compiler.hpp` `NativeBackend.hpp` `eko_runtime.h` | 前后端切 2 人 |
| M4 | `TypeChecker.hpp`(新建) | 单线 |

**`VMOptimized.hpp` 和 `VM.hpp` 必须同一线改。** 技术债 #2 说明了它们行为不一致,
再拆两个人改会再制造一次分叉。

---

## 10. 全局纪律(所有里程碑适用)

**写文件:**
- 禁用 PowerShell `Set-Content` / `Out-File` / `>` 重定向。
  PS 5.1 会写 UTF-16 —— 历史上 `composite2.fsh` 曾被写成 9665→19332 字节、9665 个 NUL,
  git 判为二进制、diff 全面失效。
- `-Encoding utf8` 会带 BOM(见 §1.4)。
- **用 Edit 工具或 `git apply`。**

**验证:**
- 改完必跑 `powershell -File C:\poject\litematica-preview\tools\check-encoding.ps1 -Root C:\poject\litematica-preview\ekolang`
- 改完必跑 `python test\run_all_expected.py`,结果写进报告。
- **禁止修改任何 `.expected` 让测试变绿。** 这是本项目最重要的一条纪律 ——
  `test/.expected-audit.md` 已查明 61/72 的 golden 来源不明,
  再改一次会让 L3 进一步膨胀。

**git:**
- 唯一允许写操作的是 S6 线。当前工作基线在分支 `ai/20260930-204257-struct-chan-audit`(`186795f`)。
- 实施线只改代码、跑测试、写报告。
- 每个里程碑一个提交,提交信息里必须包含**实测测试输出**和**回退方式**。

**诚实边界:**
- 任何"预计能跑通""应该没问题"都不算交付。
- 做不到就写"做不到 + 卡在哪一步"。这比半成品有价值得多。

---

## 11. 附录:本规格的数据来源

| 章节 | 来源 |
|---|---|
| §1.1 | 实测 `run_all_expected.py`(2026-09-30 20:44) |
| §1.2 | `doc/backend-diff-results.md` §7 |
| §1.3 | `docs/语言技术文档.md` §12 已知技术债 |
| §1.4 | 实测 `check-encoding.ps1` |
| §2.1 | 实测 grep 统计 |
| §2.2 | 实测读 `VMOptimized.hpp` / `GC.hpp` |
| §2.3 | `interpreter/core/Value.hpp` 全文 109 行、`Object.hpp:47` |
| §2.4 | `GC.hpp` sweep() 实现 |
| §2.5 | `Object.hpp` ArrayObject 注释 |
| §5 | 全部为设计方案,标注"新文件"的部分**尚不存在** |
| §8 | `docs/语言技术文档.md` §1.2.1、`NativeBackend.hpp` 120764 B |

**假设台账(v1.1 已全部结清):**

| 编号 | v1.0 假设 | 实测结论 | 状态 |
|---|---|---|---|
| A1 | `alignof(Object) >= 8` | 10 个类型全部 == 8,`static_assert` 通过 | ✅ **成立** |
| A2 | native 走 VM 的 GC 还是独立 `new` | **独立 `new`**,零 GC、零根注册、`eko_runtime.h` 不 include 任何 VM 头 | ✅ **已结清(情况 B)** |
| A3 | `64 位指针低 16 位恒为 0` | **不成立**(>99.9% 非 0)。方案需 2 bit,实测可用 4 bit | ⚠ **表述被推翻,方案存活** |
| A4 | `--gc=none` 下 `gc_oom.eko` 会 OOM | **未验证** —— `--gc=none` 还接不上,见 §5.6 | ⏳ 挂起 |
| A5 | `sizeof(Value)` 16→24 的影响 | 尺寸属实(+50%),但退化不均匀:主循环 +8%,调用帧 +35%;opcode 实为 100 条 | ✅ **已量化** |

**新发现(不在 v1.0 假设表里):**

| 编号 | 内容 | 严重度 |
|---|---|---|
| B1 | `BytecodeFile.hpp:162/:238` 把 `int64` 常量截断成 u32,**缓存默认开启** → 同一 `.eko` 连跑两次结果不同 | **P1**(见 §4.2 末) |
| B2 | `ArenaAllocator` 曾违反 16 字节对齐(返回指针 ≡8 mod 16) | **已修**,复测 GCD=0x10 |

---

## 12. 第二轮:唯一的瓶颈是接线

第一轮 10 条线全部交付,`74/74 passed`,但 **M2 的核心目标没达成**:
`--gc=none` 参数被识别却无法启用。

**原因不是缺代码,是缺一根线:**

```
VMOptimized.hpp:98   GarbageCollector gc;        ← 按值的具体类型
VMOptimized.hpp:2858 GarbageCollector& getGC()    ← 返回具体类型的引用
VM.hpp             (同构,11 处 gc.* 调用)
        ↓
ArenaAllocator + NoneGC 已经写好并通过 130 项自测
        ↓
        ↑ 断在这里:没有任何代码把它们接到 VM
```

**M1-E(单线,下一轮的唯一任务):**

| 步骤 | 内容 |
|---|---|
| 1 | 两个 VM 头文件里 GC 成员改成 `IGC*`,适配 13 + 8 处 `gc.*` 调用 |
| 2 | `Interpreter.hpp` 的 `initVM()` 读 `core/GcOptions.hpp` 的 `gcOptions()` 选实现 |
| 3 | 收敛 `VMOptimized.hpp` 的 4 个 `registerObject` 调用点(目标 == 0) |
| 4 | 删掉 `HeapGC.hpp:324` `markValue()` 里的 `drainMark()`,与 IGC 契约对齐 |

**为什么必须单线:** 步骤 1 和 3 都在 `VMOptimized.hpp` + `VM.hpp`,
技术债 #2 已经说明这两个文件行为不一致,拆两个人改就是再制造一次分叉。
**步骤 2 和 3 会互相影响**(改成员类型 vs 收敛调用点),也不能拆。

**完成判据:**

```
[ ] ekoc --gc=none test_xxx.eko  真正跑起来(不是拒绝执行)
[ ] --gc=mark-sweep 与 be191d0 基线逐字节相同
[ ] 74 passed / 0 failed(两个策略各一次)
[ ] grep -c "registerObject" VMOptimized.hpp == 0
[ ] grep -c "GarbageCollector" VMOptimized.hpp VM.hpp == 0
[ ] --gc=bogus 仍给清晰错误(不许因为接线了就放松校验)
[ ] A4 顺便结清:--gc=none 下 gc_oom.eko 到底 OOM 不 OOM,给实测数据
```

> **这一步做完,规格书 §3.1 决策一(选 B 方案,布局可换)才算真正落地。**
> 在此之前,GC 只能换"接口",换不了"实现"—— 那不是库化,是包装。
