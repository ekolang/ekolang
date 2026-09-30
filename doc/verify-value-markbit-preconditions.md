# 核实:低位 GC 标记位方案的三条前提(§4.2 / §11 A1·A3)

审计人:未参与 GC 库化实现的独立调研会话
基线:`ai/20260930-204257-struct-chan-audit` = `186795f`(已核对)
日期:2026-09-30
平台实测:gcc 16.2.0 / `_WIN32=1` / `sizeof(void*)=8`
调研代码:`build/agent-markbit/`(`probe_layout.cpp` / `probe_align.cpp` / `probe_bump.cpp` / `probe_bench.cpp` / `cache_probe.eko`)
**`interpreter/` 下未改动任何文件。**

---

## 0. 结论速览

| 假设 | 规格书表述 | 实测结论 |
|------|-----------|---------|
| **A1** `alignof(Object) >= 8` | 硬前提,不成立则方案作废 | **成立**。10 个类型全部 `alignof == 8`,`static_assert` 通过 |
| **A2** 64 位指针低 16 位恒为 0 | 「x86-64 Windows/Linux 成立」 | **表述不成立**(低 16 位在 >99.9% 的样本里非 0)。**但方案只需 2 bit,而实测有 4 bit 可用 → 方案本身仍可行** |
| **A3** `sizeof(Value)` 16 → 24 | 「94 条 opcode 性能全部退化」 | 尺寸**属实**(16→24,+50%),但**「94 条 opcode 全部退化」的表述是错的**:退化不均匀,主循环 +8%,调用帧路径 +35%。且 opcode 实为 **100** 条,不是 94 |

**低位标记方案:仍然可行,但规格书 §4.2 的论证基础有两处事实错误,实施前必须改写。**
详见 §5。

### 调研过程中撞见的两个现存缺陷(不属于我负责的章节,但都在 §4.2 的地基上)

| 缺陷 | 位置 | 实测证据 |
|---|---|---|
| **`ArenaAllocator` 曾违反 `IAllocator` 的 16 字节对齐契约**,返回指针全部 ≡8 (mod 16),低位标记余量从 4 bit 掉到 3 bit | `dataOffset()` 与 `return blk->data` 自相矛盾(实测于修复前);**M1 那条线已于 21:07:16 修复,复测 GCD=0x10** | 见 §2.4 |
| **字节码缓存把 `int64` 常量截断成 `u32`**,同一源文件第 1 次与第 3 次运行结果不同;缓存**默认开启** | `BytecodeFile.hpp:162` 写 u32 / `:238` 读 u32 | 同一文件连跑三次:`big` 由 `5000000000` 变 `705032704`;见 §4.4 |

> **编号提醒**:任务书与规格书 §11 的编号不一致。规格书 §11 是
> A1=`alignof(Object)>=8`、A2=「native 走 VM 的 GC 还是独立 new」、A3=「指针低 16 位恒 0」、A4=`--gc=none` OOM。
> 任务书把 A2 改成了「低 16 位」、A3 改成了「sizeof 影响」,并把规格书的 A2 移进了「额外」项。
> 本报告**同时覆盖规格书 A1–A4 与任务书 A1–A3**,并在每节标注对应编号。

---

## 1. A1:`alignof(Object) >= 8` —— **成立**

`probe_layout.cpp` 直接 include 仓库真实头文件(`core/Value.hpp`、`core/Object.hpp`、`runtime/Syscall.hpp`、`runtime/Hook.hpp`),
**不重新定义任何类型**,避免测到「我抄的版本」。

```
=== A1: alignof / sizeof (真实类型) ===
  Value            sizeof=16   alignof=8   ok
  Object           sizeof=16   alignof=8   ok
  StringObject     sizeof=24   alignof=8   ok
  ArrayObject      sizeof=24   alignof=8   ok
  MapObject        sizeof=40   alignof=8   ok
  FunctionObject   sizeof=72   alignof=8   ok
  ClosureObject    sizeof=40   alignof=8   ok
  ChannelObject    sizeof=72   alignof=8   ok
  eko::SocketObject sizeof=72   alignof=8   ok
  eko::TaskObject  sizeof=32   alignof=8   ok
```

**任务书特别点名的柔性数组成员:实测没有把对齐拉低。**

```
  offsetof(Value, type)      = 0
  offsetof(Value, as_object) = 8
  offsetof(StringObject, length)  = 16
  offsetof(StringObject, chars)   = 20
  offsetof(ArrayObject, elements)  = 24
```

- `char chars[0]`(`Object.hpp:58`):零长数组,自身对齐 1,但它**追加在父类之后**,
  整体对齐取 `max(alignof(Object)=8, 1) = 8`。`sizeof(StringObject)=24` 是被
  `alignof(Object)=8` 向上取整的结果,不是被 `chars[0]` 决定的。
- `Value elements[0]`(`Object.hpp:121`):零长数组,自身对齐 = `alignof(Value) = 8`,
  同样不降低对齐。

**为什么全部 ≥ 8**:`Object` 有 `Object* next`(`Object.hpp:49`),指针把 `alignof(Object)`
钉在 8;C++ 标准保证 `alignof(派生类) >= alignof(基类)`,所以所有派生类自动 ≥ 8。
`static_assert(alignof(Object) >= 8)` 实测编译通过。

> 附带结论:因为对齐由 `Object* next` 提供,**低位标记位在 `Object` 家族上永远安全**,
> 这一点不依赖具体对象类型,是 A1 成立的根本原因。

---

## 2. A2(任务书编号)/ A3(规格书编号):指针低位 —— **表述不成立,方案仍可行**

### 2.1 先按规格书原话测:低 16 位是否恒为 0

`probe_layout.cpp` 第一轮,每类 200 万~300 万个样本:

```
  (a) new char[N]           n=2000000  low16!=0 的个数=1999677  最大低16=0xfff0
  (b) malloc                n=2000000  low16!=0 的个数=2000000  最大低16=0xe420
  (c) StringObject::create  n=500000   low16!=0 的个数=499997   最大低16=0xfff0
```

**规格书 §11 写「x86-64 Windows/Linux 成立」是错的。**
「低 16 位恒为 0」不是 x86-64 的硬件属性,而是 **Windows 原生 CRT 堆**的行为;
MinGW 工具链下不成立。`malloc` 更是 300 万个样本**全部**低 16 位非 0。

### 2.2 但真正要问的是「有多少 bit 确定空闲」

方案只需要 `bit0`(标记)+ `bit1`(forwarded)= **2 bit**。
所以精确问题是**分配器的实际对齐粒度** = 全部地址的 GCD。`probe_align.cpp`:

```
  __STDCPP_DEFAULT_NEW_ALIGNMENT__ = 16
  alignof(std::max_align_t)        = 16

  (a) new char[N]        n=3000000  GCD=0x010  可用低位=4   低1位非0=0  低2位非0=0  低4位非0=0  低8位非0=2861266
  (b) malloc             n=3000000  GCD=0x010  可用低位=4   低1位非0=0  低2位非0=0  低4位非0=0  低8位非0=2768801
  (c) calloc             n=3000000  GCD=0x010  可用低位=4   低1位非0=0  低2位非0=0  低4位非0=0  低8位非0=2768561
  (d) ::operator new     n=1000000  GCD=0x010  可用低位=4   低1位非0=0  低2位非0=0  低4位非0=0  低8位非0=954712
  (e) _aligned_malloc(16) n=500000  GCD=0x010  可用低位=4   低1位非0=0  低2位非0=0  低4位非0=0  低8位非0=456779
  (f) new char[4096]     n=200000   GCD=0x010  可用低位=4   低1位非0=0  低2位非0=0  低4位非0=0  低8位非0=187501
```

**结论:6 种分配路径、1500 万个样本,低 1/2/4 位非 0 的次数都是 0。
对齐粒度实测 16 字节 → 4 个低位确定空闲。**

这不是运气:`__STDCPP_DEFAULT_NEW_ALIGNMENT__ = 16` 与
`alignof(std::max_align_t) = 16` 是语言/ABI 层保证,`operator new` 必须返回 16 字节对齐内存。
第 8 位起就进入实际地址(低 8 位非 0 约 92%~95%)。

**所以:规格书的结论(低位可用)对,给出的理由(16 位)错。真实余量是 4 bit,不是 16 bit。**

### 2.3 真正的风险:这个保证将来会从 GC 手里丢掉

**当前 16 字节对齐来自系统分配器,不是来自 GC。**
而 §5.1(`IAllocator`)与 §6.2(`--gc=none` + arena)一旦落地,**GC 自己就成了分配器**,
对齐保证将取决于 bump 指针的推进步长。`probe_bump.cpp` 用真实 `sizeof` 模拟:

```
  全部对象 sizeof 的 GCD = 8 字节（Object 16 / String 24 / Array 24 / Map 40 / Function 72 / Closure 40 / Channel 72）

  bump: 只分配 StringObject(24)   stride=24  GCD=0x8  可用低位=3   够用(bit0+bit1)
  bump: 只分配 Object(16)         stride=16  GCD=0x10 可用低位=4   够用(bit0+bit1)
  bump: 只分配 MapObject(40)      stride=40  GCD=0x8  可用低位=3   够用(bit0+bit1)
  bump: 混合 16/24/40/72         stride=8   GCD=0x8  可用低位=3   够用(bit0+bit1)
```

**按 `sizeof` 推进的 bump allocator 只能保证 8 字节对齐 → 3 bit。**
若再加分代 young/old 位(§2.3 提到的分代 GC 诉求),就是 3 bit 用满、**余量归零**。

**这是本报告最重要的一条实施约束:**
低位标记的余量不是「白来的 16 bit」,而是**必须由 GC 自己的分配器显式维护的不变量**。
一旦 M1/M2 的 arena 忘记向上取整到 16,标记位会**静默踩到真实地址**——
不报错、不崩,只是把指针指到错误位置,后续所有行为不可预测。

### 2.4 ⚠ 上述风险**已经发生过一次**(已修,但需要护栏防止复发)

> **状态(复核于 `ArenaAllocator.hpp` 最后修改 21:07:16):已修复。**
> 下文是**修复前**的实测记录,保留作为证据与回归风险说明。

我在写完 §2.3 之后去跑了 M1 那条线**已经落地**的
`interpreter/core/ArenaAllocator.hpp`(不是我复刻,是真的 include 进来跑),
结果 §2.3 的预测**当场应验**:`ArenaAllocator` 返回的指针只有 **8 字节对齐**,
违反了 `IAllocator.hpp:96-101` 写明的接口契约(「必须至少按 `alignof(std::max_align_t)` 对齐」)。

修复前实测 `probe_arena.cpp`(真实 `ArenaAllocator`,混合真实 `sizeof` 变长负载 20 万次):

```
  分配 200000 块, 累计 11828347 字节
  全部地址 GCD = 0x8  -> 对齐粒度 8 字节, 空闲低位 = 3
  低2位非0 = 0    低4位非0 = 200000    低8位非0 = 200000
  全部指针低4位为0? *** 否 ***
```

**20 万个指针全部 ≡ 8 (mod 16)。**

`probe_arena3.cpp` 打印真实地址序列(固定 16 字节步长,步长本身是对的 0x10):

```
  [ 0] 00000231c856a058  low8=0x58  &7=0  &15=8
  [ 1] 00000231c856a068  low8=0x68  &7=0  &15=8
  [ 2] 00000231c856a078  low8=0x78  &7=0  &15=8
```

**步长 16 正确,基址错了 8。** 根因定位(同一探针 F 段):

```
  返回的 data 指针        = ...058  (mod 16 = 8)
  若 data 偏移=24: blk=...040 (mod 16=0)   <-- blk 本身是 16 对齐的
  若 data 偏移=32: blk=...038 (mod 16=8)
  结论：data 落在偏移 24（= offsetof(Block,data)，落在 sizeof 的尾部填充里）
```

**根因:`dataOffset()` 与 `return blk->data` 自相矛盾。**

- `dataOffset() { return alignUp(sizeof(Block), kAlign); }`
  → `sizeof(Block) = 32`(已含 8 字节对齐填充),`alignUp(32,16) = 32`。
- 但 `data` 是最后一个成员 `uint8_t data[1]`,前三个 8 字节成员占 24,
  **实际偏移是 24**。
- `allocSlow()` 的 `return blk->data;` 返回的是**成员真实地址 `blk + 24`**,
  而不是 `dataOffset()` 算出来的 `blk + 32`。
- 于是「块内偏移向上取整到 16」这件事,作用在一个**本身就错位 8 字节的基址**上,
  取整白做。

修复前的注释白纸黑字写着
「实际偏移 = `alignUp(sizeof(Block), kAlign)`，非 `sizeof(Block)`」——
**这条注释是错的**,而且它正是错误得以潜伏的原因:读代码的人会以为对齐已经被处理好了。
**我自己第一版结论就栽在这条注释上**(见 §7.3)。

**这不是内存安全问题:** 分配了 `dataOffset() + cap` = 32 + cap,
使用被 `want <= capacity - off` 限制在从偏移 24 起算的 `cap` 字节内,
最大触及 `blk + 24 + cap < blk + 32 + cap`,不越界。每块浪费 8 字节。
**但它让低位标记余量从 4 bit 掉到 3 bit** —— 叠加分代位后余量归零。

**当前状态(修复后复测,同一探针、同一负载):**

```
  全部地址 GCD = 0x10  -> 对齐粒度 16 字节, 空闲低位 = 4
  奇数负载 100000 次: GCD=0x10 空闲低位=4  低4位非0=0  -> 仍 16 字节对齐
```

M1 那条线已把返回语句改成 `return reinterpret_cast<uint8_t*>(b) + dataOffset();`
(现在的 `:291`),并在 `:272-276` 补了注释说明「`blk->data` 拿到的是 base+24」
与「每块浪费 8 字节」——与本报告的诊断一致。

**残留风险(为什么还需要护栏):**

这个 bug 从落地到被发现存在了约十分钟,期间**没有任何编译错误、没有任何测试失败、
没有任何断言触发**。它的表现形式是「一切正常」,只有专门去测量指针低位才能看见。
如果将来有人重构 `Block` 布局(比如加一个成员),或者把 `kAlign` 调小省空间,
同样的静默失效会再来一次。因此 §5 的第 1、2 条不是「保险起见」,而是针对这个
**已经实际发生过**的失效模式的直接对策。

**这不是内存安全问题:** 分配了 32 + cap,使用被 `want <= capacity - off` 限制在
从偏移 24 起算的 cap 字节内,最大触及 `blk + 24 + cap < blk + 32 + cap`,不越界。
每块浪费 8 字节。**但它让 §4.2 的低位标记余量从 4 bit 掉到 3 bit**,
方案本身(需要 2 bit)仍可行,只是叠加分代位后**余量归零**。

### 2.5 对 §2.3 预测的事后校验

| §2.3 的预测 | 实测 | 结论 |
|---|---|---|
| bump 按 `sizeof` 推进 → 8 字节对齐 → 3 bit | 真实 arena **3 bit** | 预测**正确** |
| 「一旦 arena 忘记取整到 16,标记位会静默踩到真实地址」 | arena 取整做了,但**基址错位**,净效果一样 | 风险**已发生**,只是路径不同 |
| 「余量不是白来的,必须由分配器显式维护」 | 契约已写进 `IAllocator.hpp:96-101`,实现未满足 | 需要**断言**,不能只靠文档 |

---

## 3. A3:`sizeof(Value)` 16 → 24 的实际影响(任务书编号)/ 规格书 A3

### 3.1 尺寸假设:**属实**

```
  sizeof(Value)          = 16
  sizeof(ValuePlusMeta)  = 24   (加 uint64_t gc_meta)
  增长 = 8 字节 (50%)
  低位标记方案 sizeof(Value) = 16 (不变,仅占用 as_object 的 bit0/bit1)
```

规格书「加字段会让 `sizeof(Value)` 从 16 涨到 24」**准确**。

### 3.2 opcode 条数:**规格书说 94,实测 100**

`Opcode.hpp` 的 `OP_` 枚举项实测 **100 条**(`OP_COUNT` 是哨兵,不算指令)。
差值来自 struct / chan 那批新指令。规格书的 94 已过期。

### 3.3 量化:退化并不均匀

`probe_bench.cpp` 复刻 `VMOptimized` 的寄存器堆访存形态
(`MAX_REGISTERS=256`,每条指令分散写 `dst`、集中读 `src`),对比 16B 与 24B 两种 `Value`:

```
=== 布局事实 ===
  registers[256]: V16 = 4096 字节, V24 = 6144 字节 (+2048, +50%)

=== 基准 1：解释器主循环（20000000 步 x 5 轮）===
  V16: 中位 40.5 ms  (2.023 ns/步)   最优 36.4 ms
  V24: 中位 43.8 ms  (2.188 ns/步)   最优 39.9 ms
  => 中位退化 +8.16%   最优退化 +9.48%

=== 基准 2：每调用帧保存/恢复 256 个寄存器（200000 帧 x 5 轮）===
  V16: 中位 17.6 ms  (88.2 ns/帧)   最优 16.8 ms
  V24: 中位 23.8 ms  (119.0 ns/帧)   最优 23.8 ms
  => 中位退化 +34.95%   最优退化 +36.26%
```

**「94 条 opcode 的性能全部退化」这个表述会误导实施者**,原因:

1. 退化**不是按 opcode 条数摊薄**的,而是集中在**内存流量**上。
   几乎所有 opcode 都是 `registers[dst] = ...` 的直接内存写,单条成本几乎不变;
   真正变贵的是**工作集变大**导致的 cache 压力。
2. 代价分布极不均匀:主循环 **+8%**,而
   `VM.hpp:676/754/1152` 的 `frame.savedRegs.assign(registers, registers + MAX_REGISTERS)`
   —— **每次函数调用都要拷贝全部 256 个寄存器** —— **+35%**。
   函数调用密集的代码(递归、闭包、方法派发)受影响远大于算术密集的代码。
3. 「全部退化」暗示存在统一阈值,实测没有。

> 这是合成基准,不是 ekolang 真实解释器;绝对值不可直接引用,**请按量级使用**
> (主循环 ~8%,调用帧路径 ~1/3)。

### 3.4 按值传递的 `Value` 实际很少

规格书暗示「大量按值传递」。实测:全 `interpreter/` 里
**按值传参/返回 `Value` 的函数签名只有 17 行**(`Value xxx(...)` 形式 14 处),
绝大多数是 `Value` 存放在 `registers[]` 数组里直接读写,不是按值在栈上传。

**这进一步说明:决定性能的不是「按值传递多少处」,而是寄存器堆的大小。**

---

## 4. 额外项:`Value` 布局变化会波及哪些地方

### 4.1 `EkoValue`(native)与 VM `Value` **布局不一致** —— 不可互相 memcpy

`eko_runtime.h:47` 起:

| | VM `Value`(`Value.hpp:19`) | native `EkoValue`(`eko_runtime.h:47`) |
|---|---|---|
| sizeof | 16 | 16 |
| 偏移 0 | `ValueType type` | payload `union raw[0..7]` |
| 偏移 8 | payload union | `tag` |

**两者字段顺序正好相反。** `eko_runtime.h:48-58` 的注释只说「也是 16 字节」,
容易被误读成布局一致。实测:VM 侧 `offsetof(Value,type)=0`、`offsetof(Value,as_object)=8`;
native 侧注释自述 `tag` 在偏移 8、payload 在 `raw[0..7]`。

**后果**:
- 不能在两者之间 `memcpy` 或做布局层面的类型双关。
- 若将来想让 native 复用 VM 的标记位方案,**必须先统一布局**;
  现在两边的低位用法也是各自独立设计的(见 4.2)。
- `sizeof(Value)` 涨到 24 后,`EkoValue` 仍是 16,两边差距进一步拉大,
  但**不影响正确性** —— 它们本就不共享内存。

### 4.2 `eko_runtime.h` 已经对 payload 低位做了位运算 —— 先例与冲突面

`eko_runtime.h:240-243`:
```cpp
std::string_view asStr() const {
    if (raw[0] & 1u)                                   // bit0 = 内联串标志
        return std::string_view(reinterpret_cast<const char*>(raw) + 1, raw[0] >> 1);
    return std::string_view(static_cast<EkoStr*>(p)->s);
}
```

native 侧**已经占用了 payload 的 bit0**,但语义完全不同:
它是「字符串是否内联在 payload 里」的标志,**且仅在 `tag == STR` 时有效**。
指针解释走的是另一分支。所以与「指针低位打标记」**不冲突**。

但要记录两点:
1. 这是**低 bit 复用的先例** —— 说明这个代码库接受这类技巧,也说明它需要被文档化。
2. 如果 native 侧将来引入 GC 并想复用 bit0,**会与字符串内联标志直接撞车**。
   届时必须给 native 分配不同的 bit 预算,不能照抄 VM 侧设计。

其余对 `EkoValue` 的操作都是**构造/赋值/比较**,没有 `memcpy`、没有序列化。

### 4.3 字节码文件格式:**不存 `Value` 原始布局,无需改格式**

`BytecodeFile.hpp:97` 存的是 `std::vector<Value> constants`,但
**`:152-181` 是逐字段 `switch (ValueType)` 显式写出的**,不是整块 dump:

```
  NIL / BOOL      -> 1 字节
  INT             -> writeU32(uint32_t)        (:162)
  FLOAT           -> 拆成两个 u32 写 bits      (:164-168)
  OBJECT          -> 写字符串内容 + 长度       (:171-175)
```

`MAGIC = "LKGB"`,`VERSION = 4`(`:40-55`);读回时 `:205` 校验版本,不匹配就拒绝。

**结论:`sizeof(Value)` 变化不影响字节码文件格式,不需要 bump VERSION。**
常量是按语义序列化的,不是按内存布局。

### 4.4 ⚠ 附带发现:字节码缓存把 `int64` 常量截断成 `u32` —— 已实测复现

这不在我任务范围内,但它就在「`BytecodeFile` 怎么存 `Value`」这个问题下面,必须报告。

`BytecodeFile.hpp:162` 写:`writeU32(ofs, static_cast<uint32_t>(c.getInt()));`
`BytecodeFile.hpp:238` 读:`v = Value::fromInt(static_cast<int64_t>(readU32(ifs)));`

**写 32 位、读 32 位 → 任何超出 32 位的 `int` 常量在缓存往返后被截断。**
而缓存**默认开启**(`Interpreter.hpp:47 enable_bytecode_cache = true`),
只有 `--no-cache` / `-nc` 才关(`main.cpp:153`)。

实测(`build/agent-markbit/cache_probe.eko`,同一份文件连续跑三次):
```
run 1 (--no-cache):  neg: -70000    big: 5000000000
run 2 (首次,写缓存): neg: -70000    big: 5000000000
run 3 (读缓存):      neg: -70000    big: 705032704     <-- 被截断
```
`705032704 = 5000000000 mod 2^32`。**同一个源文件,第一次和第三次给出不同答案。**

**为什么这条必须报告**:整个 golden 测试体系依赖「同一输入 → 同一输出」。
缓存默认开启 + 常量被截断,意味着**一个用例可能第一次通过、第二次失败**,
而且失败点与被测代码无关。这会污染 §4.3 要求的「行为不变验证基线」。

建议(不在本任务范围,仅记录):`:162` 改 `writeU64`,`:238` 改 `readU64`,
并 bump `VERSION`(因为旧缓存里已经存在被截断的常量,必须失效)。

### 4.5 规格书 A2(native 走哪套内存管理)—— 附带核实

`eko_runtime.h` 用的是**引用计数,不是 VM 的 GC**:
- `eko_runtime.h:43` `std::atomic<long long> rc;`(注释说明必须原子,`go`/`defer` 会并发 `++rc`)
- `:175-181` `retain()` / `release()`,最后一个引用消失时 `delete s`
- `:89` 注释原文:「只是 Go 靠 GC 回收,这里靠计数。两条路的**区别只有回收方式**」

**结论:M1 的 GC 接口抽象不需要同步改 native。**
低位标记方案是纯 VM 侧的事。这条对 §8 的工作量估算是好消息。

---

## 5. 总判定:低位标记方案在我实测后是否仍然可行?

### 可行,但规格书 §4.2 的论证必须先改写

| 规格书原表述 | 实测 | 处置 |
|-------------|------|------|
| 「必须验证的前提:`alignof(Object) >= 8`」 | **成立**,且由 `Object* next` 结构性保证 | 保留 |
| 「64 位指针只用低 48 位,高 16 位全零」 | **不成立**。低 16 位在 >99.9% 样本里非 0 | **删除这句话**,它会误导实现者以为有 16 bit 可用 |
| 「低 16 位恒为 0」(§11 A3) | **不成立** | **改写为**「实测对齐粒度 16 字节,4 个低位确定空闲;由 `__STDCPP_DEFAULT_NEW_ALIGNMENT__=16` 保证」 |
| 「94 条 opcode 性能全部退化」 | 尺寸属实(+50%),但退化不均匀:+8%(主循环)/ +35%(调用帧);opcode 实为 100 条 | **改写为**量化数字,并说明代价来自内存流量而非 opcode 条数 |
| 「低 3 位够用」的隐含安全 | 今日 4 bit;**已落地的 `ArenaAllocator` 实测只有 3 bit** | **新增硬约束**,见下 |
| (隐含)「分配器会给出对齐」 | `IAllocator.hpp:96-101` 已把 16 字节写成契约;`ArenaAllocator` **曾**返回 ≡8 (mod 16),**现已修复并复测通过** | 契约成立,但**需要断言锁住**(§2.4) |

### 实施前必须补上的三件事(否则方案会在 M1/M2 之后静默崩溃)

1. **把对齐变成分配器的显式不变量,而不是假设。**
   §5.1 的 `IAllocator` 里 bump 指针推进必须**向上取整到 16**
   (`ptr = (char*)(((uintptr_t)ptr + 15) & ~(uintptr_t)15)`),
   并加 `static_assert(alignof(...) >= 8)`。否则混合尺寸下只剩 3 bit,
   一旦叠加分代位就归零。

   > **这一条不是假设,已经真实发生过一次**:`ArenaAllocator` 曾返回 ≡8 (mod 16)
   > 的指针(§2.4),静默失效约十分钟,无编译错误、无测试失败、无断言触发,
   > 靠专门测量指针低位才看得见。已修复,但**同样的失效会因重构 `Block` 布局
   > 或调小 `kAlign` 而再来一次**,所以需要断言而不是仅靠注释与文档。

2. **加运行期调试断言。**
   debug 构建下在 `fromRawPtr()` / `rawPtr()` 里断言 `(uintptr_t)p & 0xF == 0`。
   低位被误用时**不会崩,只会静默指向错误地址** —— 这是最难查的一类 bug,
   必须在开发期就炸出来。

3. **`Value` 的所有访问必须走包装器**(规格书 §4.2 已提,这里确认它是**唯一**的兼容层)。
   实测 `GC.hpp` / `VMOptimized.hpp` 里有大量 `val.getObject()` 直接使用;
   只要漏一处,标记位就会在那一处被当作地址的一部分算进去。
   建议在 `getObject()` 上加 `[[deprecated]]` 或改名强制迁移,
   而不是只提供新 API 然后靠自觉。

### 如果需要更多位余量,替代方案(按推荐度排序)

| 方案 | 位余量 | 代价 |
|------|-------|------|
| **A(推荐)** 保持 `Value` 16 字节,低位标记,bump 取整到 16 | 4 bit(标记+forwarded+分代 3 bit,余 1) | 几乎为零;需守住取整 |
| B 接受 `sizeof(Value)=24`,加 `uint64_t gc_meta` | 不受限 | 主循环 +8%,调用帧 +35%;且 native 侧 `EkoValue` 仍是 16,两边分叉 |
| C `Value` 保持 16,GC 元数据放对象头(现状)+ 侧表 | 不受限 | `Object` 已有 `marked`,但移动 GC 仍需改写全部引用,等于没解决问题 |

**我建议 A。** 它保住了 §4.2 想要的「不改任何 opcode 源码」,代价只是一条
分配器取整 + 一个 debug 断言,而实测显示 4 bit 完全够用。

**唯一的前置动作:给分配器补对齐断言。** 当前 `ArenaAllocator` 的对齐已实测为 16 字节
(§2.4,修复后 GCD=0x10),方案有余量;但这个性质**没有任何断言保护**,
且已经因为一个错误的注释 + 一处不一致的返回语句而失效过一次。
建议在 `IAllocator::alloc` 的实现里加 debug 断言 `(uintptr_t)p & 0xF == 0`。
不补的话,余量随时可能从 4 bit 掉到 3 bit,再叠加一个分代位就归零 ——
而这种失败是**静默的**,不崩、不报错,只把指针指到错误位置。

---

## 6. 复现方式

```powershell
cd C:\poject\litematica-preview\ekolang
New-Item -ItemType Directory -Force -Path build\agent-markbit | Out-Null

# A1: 全部类型的 alignof/sizeof(含柔性数组成员偏移)
g++ -std=c++17 -O2 -Iinterpreter -o build\agent-markbit\probe_layout.exe build\agent-markbit\probe_layout.cpp -lws2_32
build\agent-markbit\probe_layout.exe

# A2: 分配器实际对齐粒度(1500 万样本的 GCD)
g++ -std=c++17 -O2 -o build\agent-markbit\probe_align.exe build\agent-markbit\probe_align.cpp
build\agent-markbit\probe_align.exe

# A2 风险: 模拟 GC 自管 arena 后的对齐退化
g++ -std=c++17 -O2 -Iinterpreter -o build\agent-markbit\probe_bump.exe build\agent-markbit\probe_bump.cpp -lws2_32
build\agent-markbit\probe_bump.exe

# A2 实况: 直接 include 真实 ArenaAllocator（注意它当前用项目标准参数编译不过，
#         需 -fpermissive 绕过 char*/uint8_t* 比较；见 §2.4）
g++ -std=c++17 -O2 -fpermissive -Iinterpreter -o build\agent-markbit\probe_arena.exe build\agent-markbit\probe_arena.cpp -lws2_32
build\agent-markbit\probe_arena.exe
g++ -std=c++17 -O2 -fpermissive -Iinterpreter -o build\agent-markbit\probe_arena3.exe build\agent-markbit\probe_arena3.cpp -lws2_32
build\agent-markbit\probe_arena3.exe

# A2 根因: Block 布局推演 + ::operator new 在各尺寸下的真实对齐
g++ -std=c++17 -O2 -o build\agent-markbit\probe_arena2.exe build\agent-markbit\probe_arena2.cpp
build\agent-markbit\probe_arena2.exe

# A3: 16B vs 24B 性能量化
g++ -std=c++17 -O2 -o build\agent-markbit\probe_bench.exe build\agent-markbit\probe_bench.cpp
build\agent-markbit\probe_bench.exe

# 附带发现: 字节码缓存截断 int64 常量(需自建 ekoc)
g++ -std=c++17 -O2 -Iinterpreter -DEKO_VERSION_MAJOR=0 -DEKO_VERSION_MINOR=1 -DEKO_VERSION_PATCH=0 `
    -o build\agent-markbit\ekoc.exe interpreter\main.cpp interpreter\console\console.cpp -lws2_32
build\agent-markbit\ekoc.exe --no-cache build\agent-markbit\cache_probe.eko   # 正确
build\agent-markbit\ekoc.exe            build\agent-markbit\cache_probe.eko   # 首次，写缓存
build\agent-markbit\ekoc.exe            build\agent-markbit\cache_probe.eko   # 读缓存 -> 值被截断
```

---

## 7. 我自己的两处失误(记录在案)

1. **`probe_layout.cpp` 第一轮里的 A3 可编码性自检是我写错的**:
   我拿 `0x00007fffdeadbeef` 当探针值,而它 bit0 本来就是 1,
   于是 `|1` 不变、`&~1` 把它改掉了,自检报 `*** FAIL ***`。
   那是**我的测试**有 bug,不是方案有问题。已用真正 8 对齐的
   `0x00007fffdeadbee0` 重做,`probe|1`/`probe|3` 回解均正确。
   我把它记下来,是因为如果不复核就会误报「方案连编码都不成立」。

2. **A2 我第一轮只测了「低 16 位是否为 0」,结论会是「方案作废」。**
   但方案只需要 2 bit,问错了问题。改成测**全部地址的 GCD**(=真实对齐粒度)之后,
   答案变成「4 bit 可用,方案可行」。
   **一个只回答「我被问的那个问题」的测量会给出过于悲观的结论。**

3. **我对 `ArenaAllocator` 的第一版结论是错的,而且错在相反方向。**
   我读了它的注释(`:229`/`:231` 声称偏移已对齐)和 `alignUp` 的代码,
   **推断**它返回 16 对齐的指针,并准备把「arena 满足前提」写成结论。
   实测跑真类:20 万个指针全部 ≡8 (mod 16)——**注释和实现互相矛盾,而我信了注释。**
   后来靠打印真实地址序列才定位到 `return blk->data` 走的是成员真实偏移 24,
   而不是 `dataOffset()` 算出的 32。
   **教训:这是别人的代码,而注释是我当时唯一的「证据」。注释不能替代实测 ——
   尤其当注释恰好在解释「为什么这里没问题」的时候。**
   (附带一提:我第一次跑这个探针时编译出的是 20 分钟前的旧版本 exe,
   一度以为是文件中途被改动;重新编译后结论不变。**测别人正在改的代码,
   要先确认 exe 的时间戳晚于源文件。**)
