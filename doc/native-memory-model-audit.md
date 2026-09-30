# native 后端内存模型审计（A2 定位 / M1 边界前置调研）

> 任务：只回答「native 走哪套内存管理」，以及规格书 §11 的假设。
> **纯只读。** `interpreter/` 与 `test/` 一个字节未改，`git status` 里那 9 个
> `M` + 8 个 `??` 全部来自其他并发 session，不是本轮改动。
> 调研代码在 `build\agent-nativemem\`（已被 `.gitignore:1` 忽略，不进版本控制）。
> 未 `git add/commit/reset/stash`。
>
> 顺手查出的任务书与规格书对不上的地方，记在 §3。

---

## 0. 五行结论

| 问题 | 结论 | 证据行号 |
|---|---|---|
| native 走 VM 的 GC 还是独立 `new`？ | **独立 `new`。零 GC、零根注册、零 mark/sweep。** 且 `eko_runtime.h` 连一个 VM 头都不 include | `eko_runtime.h:5-20,162-165,598,732,877`；`NativeBackend.hpp:6-18,91,421,1401,1408` |
| 两侧对象布局一致吗？ | **不一致。** `Value` 与 `EkoValue` 字段顺序完全相反；枚举第 3/4 项语义错位；native 连 `marked` 字段都没有 | `Value.hpp:19-26`；`eko_runtime.h:47,101,288,290,330`；`Object.hpp:44-52` |
| `sizeof(Value)` 两侧一致吗？ | **一致，都 16 字节** —— 但这恰恰是最容易得出「一致」错误结论的一项 | 实测 `probe.exe`；`eko_runtime.h:288` 有 `static_assert` |
| A3（低 16 位恒 0） | **不成立。** 99.98% 的堆指针低 16 位非零。但**不推翻 §4.2 方案**（方案只需要低 3 位，A1 成立） | 实测 `a2check.exe`；`a1check.cpp` 的 `static_assert` 编译期通过 |
| 字节码存 `Value` 吗？ | **存字段值，不存内存布局。** 逐字段手写序列化 → `Value` 加标记位**不影响**文件格式。但有两处脆弱点（其中一处是既有静默 bug） | `BytecodeFile.hpp:97,150-179,229-245`；`Value.hpp:71` |

**性质是情况 B**，且比情况 B 的预期更彻底：native 侧不只是「内存模型不一致」，
而是**根本没有内存回收**（容器零回收，字符串有引用计数）。

---

## 1. native 走的是哪套内存管理（情况 B 的完整证据）

### 1.1 GC 相关符号：零命中

对 `eko_runtime.h`（67240 B）逐符号查：

```
GarbageCollector 0    marked 0      markValue 0    collect 0
addRoot 0             root 0        sweep 0        registerObject 0
garbage 0             _gc 0         allocateRaw 0
```

唯一的 `GC` / `gc` 命中是 **`eko_runtime.h:89` 的一句注释**，拿 Go 的 GC 做类比：

> `// 这也是 Go 的做法（值是 trivially copyable 的 {ptr,len}，堆对象另有归属机制），`
> `// 只是 Go 靠 GC 回收，这里靠计数。两条路的**区别只有回收方式**，`

也就是说：**native 侧作者明确知道 Go 靠 GC，并明确选了不靠 GC。**

### 1.2 它不 include 任何 VM 头 —— 所以它**不可能**用 VM 的 GC

`eko_runtime.h` 的 include 全部内容（`:5-20`、`:1162-1174`）：

```
<string> <string_view> <iostream> <cmath> <sstream> <vector> <cstdint>
<utility> <chrono> <deque> <condition_variable> <functional> <mutex>
<thread> <atomic> <stdexcept>
<winsock2.h> <ws2tcpip.h>   |   <sys/socket.h> <netinet/in.h> <unistd.h> <cerrno>
```

全标准库 + winsock。`GC.hpp` / `Object.hpp` / `Value.hpp` **一次都没出现**。

`NativeBackend.hpp:6-18` 同样：唯一的后端依赖是 `#include "backends/eko_runtime.h"`。

### 1.3 分配路径全是 `new`

| 位置 | 代码 |
|---|---|
| `eko_runtime.h:598` | `EkoVec* nv = new EkoVec();`（`eko_append`，返回新数组） |
| `eko_runtime.h:732` | `EkoVec* nv = new EkoVec();` |
| `eko_runtime.h:877` | `EkoMap* m = new EkoMap();` |
| `NativeBackend.hpp:421` | 生成 `new EkoMap()` |
| `NativeBackend.hpp:1401` | 生成 `new EkoVec()` |
| `NativeBackend.hpp:1408` | 生成 `new EkoMap()` |

`NativeBackend.hpp` 里 `delete` 的 3 次命中**全是字符串字面量** —— 是语言的内置
`delete` 标识符映射成 `eko_map_delete`（`:1282`），不是 C++ `delete` 表达式。
同文件 `GarbageCollector` / `marked` / `gc.` / `collect()` 全部 0 命中。

### 1.4 唯一的真实 `delete`：只管字符串，不管容器

`eko_runtime.h` 里 `delete` 表达式只有一处：

```cpp
// eko_runtime.h:181
if (s && s->rc.fetch_sub(1, std::memory_order_acq_rel) == 1) delete s;
```

`EkoValue::~EkoValue()`（`:165`）调 `release(heapStr())`，而 `heapStr()`（`:168-170`）
**只认字符串**：

```cpp
EkoStr* heapStr() const {
    return (tag == T::STR && !(raw[0] & 1u)) ? static_cast<EkoStr*>(p) : nullptr;
}
```

源码自己把这件事写清楚了 —— `eko_runtime.h:162-164`：

> `// 注意：只管字符串。p 在 VEC / MAP 时指的是 EkoVec / EkoMap，那是**刻意`
> `// 不回收**的（容器没有所有权语义，泄漏是本运行时一贯的约定）。`

以及 `eko_runtime.h:82-83`：

> `// 一律 new 的版本确实能过功能测试，但它是**无界泄漏**：本运行时不回收堆对象，`
> `// 200 万个 16 字节串就把峰值内存从 3.5MB 推到 243MB`

### 1.5 我实测复现了这个行为（不是只读源码得出的）

`build\agent-nativemem\mem_probe.cpp` —— 它 `#include` 的是**真实的
`eko_runtime.h`**，路径与 `NativeBackend` 生成的代码完全相同。跑 20 万次迭代：

| 场景 | 起始 RSS | 结束 RSS | 判读 |
|---|---|---|---|
| A：每次 `new EkoMap()` 塞 8 键，立即丢弃 | 3.7 MB | **184.5 MB** | 线性上升 → **无回收** |
| B：每次造 64 字节长字符串（引用计数路径） | 184.5 MB | **184.5 MB** | 净增 **0.0 MB** → 引用计数在起作用 |
| C：每次 `new EkoVec()` 塞 8 个 int，立即丢弃 | 191.2 MB | **218.2 MB** | 线性上升 → **无回收** |

场景 A 的曲线是 40.1 → 76.3 → 112.3 → 148.4 → 184.5 MB，**五段严格等差**。

**这个区分很重要，不能笼统说「native 不回收」：**

> **native 侧对容器（数组/字典）是零回收；对 >7 字节的字符串是引用计数回收。**
> 场景 B 净增 0.0 MB 是硬数据 —— 引用计数**确实有效**，不是摆设。

### 1.6 端到端对照：同一个 .eko 程序，两端峰值内存

程序：20 万次循环，每次造一个 8 键 map 并立即丢弃。

| 后端 | 峰值工作集 | 备注 |
|---|---|---|
| VM（`ekoc.exe` 整个进程） | 106 MB | 含词法/语法/编译，不是纯 GC 行为 |
| native（生成的 exe 直接跑） | **183 MB** | 纯运行时，183MB 几乎全是泄漏的 map |

**两端 stdout 逐字节相同**（都是 `done 1600000`），峰值内存差 77 MB。

---

## 2. 两侧对象布局：差得比「分配器不同」更远

### 2.1 值类型

| | VM | native |
|---|---|---|
| 定义 | `Value`（`Value.hpp:19-26`） | `EkoValue`（`eko_runtime.h:47`） |
| `sizeof` | 16 | 16（`eko_runtime.h:288` `static_assert` 钉住） |
| 字段顺序 | `type` @ **0**，union @ **8** | union @ **0**，`tag` @ **8** |
| 枚举 | NIL=0 INT=1 FLOAT=2 **OBJECT=3** BOOL=4 | NIL=0 INT=1 NUM=2 **BOOL=3** **STR=4** VEC=5 MAP=6 |

**字段顺序完全相反。** `sizeof` 相同纯属巧合（都是 16 字节对齐到 8），
**不是布局相同**。只比 `sizeof` 会得到「一致」的错误结论。

**枚举第 3、4 项语义错位：**
- `ValueType::OBJECT = 3` ↔ `EkoValue::T::BOOL = 3`
- `ValueType::BOOL = 4` ↔ `EkoValue::T::STR = 4`

前 3 项（NIL/INT/FLOAT↔NUM）碰巧同值，是运气不是设计。

### 2.2 实证：跨侧 memcpy 会静默错值，不报错

`build\agent-nativemem\layout2.cpp`（**纯数据版**，结论由数据算出，不预设）：

| `Value` | 字节 (hex) | `Value.type` | → `Eko.tag` | → 被解释为 |
|---|---|---|---|---|
| NIL | `00 f9 bf ab aa 00 00 00 00 00 00 00 00 00 00 00 00` | 0 | 0 | NIL ✓ |
| INT 42 | `01 00 00 00 00 00 00 00 2a 00 00 00 00 00 00 00` | 1 | **42** | **越界** |
| INT 1 | `01 f9 bf ab aa 00 00 00 00 01 00 00 00 00 00 00 00` | 1 | 1 | INT ✓ |
| FLOAT 3.5 | `02 12 bd cc fd 7f 00 00 00 00 00 00 00 00 0c 40` | 2 | 0 | **NIL** ✗ |
| BOOL true | `04 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00` | 4 | 1 | **INT** ✗ |
| BOOL false | `04 17 3f 80 f7 7f 00 00 00 00 00 00 00 00 00 00 00` | 4 | 0 | **NIL** ✗ |

`INT 42` 的 `tag=42` 已经越出枚举范围（合法值 0-6）。`FLOAT 3.5` 被读成 `NIL`。

**结论：布局不兼容，且错法是静默的。**

### 2.3 容器形状：连「数组」这个概念的实现方式都不同

| | VM | native |
|---|---|---|
| 数组 | `ArrayObject`（`Object.hpp:102`）= `Object` 头 16B + `length` + `capacity` + 变长 `Value[]`，GC 分配 | `EkoVec { std::vector<EkoValue> items; }`（`eko_runtime.h:290`），24 字节 STL 容器 |
| 字典 | `MapObject`（`Object.hpp:167`）= `Object` 头 + 桶 + `Entry` 链表，自写 `hash*31` | `EkoMap { vector<vector<pair<string,EkoValue>>> }`（`eko_runtime.h:330`），16 桶 |
| 回收 | 标记-清除（`GC.hpp:282` `collect()`，`:286` 阈值翻倍） | 无（容器）/ 引用计数（字符串） |

**`Object.hpp:46` 的 `marked` 字段在 native 侧完全没有对应物** —— `EkoVec` 就
24 字节，里面只有一个 `std::vector`，连对象头都没有。

### 2.4 抓到一条假注释（它比布局不一致本身更危险）

`eko_runtime.h:56-58`：

> `// 这正是 interpreter/core/Value.hpp 里 VM 的 Value 早就在用的形状`
> `// （ValueType + union{as_int,as_float,as_object,as_bool}，也是 16 字节），`
> `// 原生侧之前是 80 字节的「全字段并排」结构。`

「16 字节」「tagged union」都对，但这条注释**隐含的「所以两侧可互换」是错的** ——
字段顺序完全相反（§2.1）。任何人读了这句就以为两侧布局可以互相复用，会踩 §2.2 的静默错值。

**按纪律我没有改它**（`eko_runtime.h` 是别人的文件，5 条线在动）。建议 M0 或 M1 的
实施者顺手改掉这一行。

---

## 3. 附带查 A2：任务书与规格书编号对不上，但问题有效

**任务书说「§11 的假设 A2：64 位指针低 16 位是否恒为 0」。规格书里 A2 不是这个。**

`doc/GC-LIBRARY-REFACTOR-SPEC.md:655-659` 的原文表：

| 编号 | 假设 | 影响 |
|---|---|---|
| **A1** | `alignof(Object) >= 8` | §4.2 低位标记方案的前提。**实测成立** |
| **A2** | native 侧 `eko_runtime.h` 走 VM 的 GC 还是独立 `new` | 决定 M1 是否必须同步改 native |
| **A3** | 64 位指针低 16 位恒为 0 | §4.2，x86-64 Windows/Linux 都成立，跨平台需确认 |
| A4 | `--gc=none` 跑 10 层嵌套 OOM | §6.2 |

「低 16 位」是 **A3**。任务书编号记错了。我照查，答案记在下面 A3 一栏，
A2（真 A2 = 本文 §1）已完成。

### A1：`alignof(Object) >= 8` —— **成立**

`build\agent-nativemem\a1check.cpp` 用 `static_assert` 编译期钉住：

```cpp
static_assert(alignof(Object) >= 8, "A1 不成立：§4.2 低位标记方案作废");
```

编译通过。实测 `alignof(Object) = 8`、`alignof(Value) = 8`、`sizeof(Object) = 16`。
`Object.hpp` 里没有 `alignas`（grep 零命中），对齐来自内含的 `Object* next` 成员。

### A3：低 16 位恒为 0 —— **不成立**

`build\agent-nativemem\a2check.cpp`（结论行由数据算出，不写死）：

| 分配方式 | 样本数 | 低 16 位非零 | 占比 |
|---|---|---|---|
| `new char[16]` | 2,000,000 | 1,999,531 | **99.9766%** |
| `malloc(16)` | 2,000,000 | 1,999,546 | 99.9773% |
| `operator new(16, align_val_t(16))` | 1,000,000 | 999,772 | 99.9772% |
| `std::string` 堆缓冲（32 字节，SSO 溢出） | 100,000 | 99,979 | 99.979% |
| 栈地址 | 3 | 3 | 100%（样本 `0x...f680`） |

本机（x86-64 Windows / MinGW g++）上 **99.98% 的堆指针低 16 位非零**。

### 但 A3 不成立**不影响 §4.2 方案**，两者不是一回事

| | A1（成立） | A3（不成立） |
|---|---|---|
| 断言内容 | `alignof(Object) >= 8` → 低 **3** 位可用 | 低 **16** 位全 0 |
| §4.2 实际需要 | ✅ 就是这个 | ❌ 远超需求 |
| 对方案的影响 | 方案**可行** | 无影响 |

§4.2 正文（`:328-329`）自己写的是：

> `**必须验证的前提:** alignof(Object) >= 8。`
> `**这是硬约束,实施者必须先实测确认,不能假设。**`

**§11 的 A3 和 §4.2 的实际需求不匹配。** A3 是「64 位指针只用低 48 位」这个
**关于地址空间的观察**，§4.2 需要的只是「对象对齐 ≥ 8」这个**关于类型布局的约束**。
A3 成立不成立都不影响方案。

> **⚠️ 规格书的一个实际风险**：如果实施者照 §11 的表去验 A3，发现不成立，
> 很可能误判「§4.2 方案作废」而改走「加字段」（`sizeof(Value)` 16→24，
> 94 条 opcode 性能退化）。**建议 M0 在 §4.2 里把 A3 换成 A1，或者直接写明
> 「只需低 3 位，不需低 16 位」。**

### 附带：低位标记在本项目已经是既成事实

`eko_runtime.h:169` 的 `heapStr()` 用 `raw[0] & 1u` 判「是否内联串」——
它**已经在 payload 的最低位做标记**（0=堆上的 `EkoStr*`，1=内联 7 字节）。
这与 §4.2 的方案同源，且能工作：内联串路径的值根本不是地址，冲突在设计上排除了。

**所以 §4.2 不是引入新技术，是把 native 侧已经在用的手法推广到 VM 侧。**
这条论据可以直接写进 M0 的风险评估。

---

## 4. 字节码文件存不存 `Value`

**存的是字段值，不是内存布局。**

- `BytecodeFile.hpp:97` `std::vector<Value> constants;` —— 内存里确实有 `Value` 对象。
- 序列化（`:150-179`）**逐字段手写**：`ofs.put(static_cast<uint8_t>(c.type))` 写 1 字节
  类型码，再 `switch` 分支写 payload。
- 读回（`:229-245`）逐字段重建 `Value`。
- **没有** `ofs.write(reinterpret_cast<const char*>(&c, sizeof(Value)))` 这种整体 dump。
- `ValueType::OBJECT` 分支（`:171-177`）写的是 `StringObject` 的**长度 + 内容**，
  不写指针。

**→ `Value` 布局变化（加标记位）不影响字节码文件格式**，前提是 `ValueType`
枚举的**数值**不变。

### 4.1 脆弱点一：枚举数值直接落盘，且没和 VERSION 绑定

`:153` `ofs.put(static_cast<uint8_t>(c.type))` 把 `ValueType` 的数值写进文件。
如果将来往 `ValueType` 插一个新值，**所有枚举值平移，旧字节码文件被静默误读**
（`INT` 的常量读成 `FLOAT`，不报错）。

文件里有 `VERSION` 检查（`:183` `ifs.get() != VERSION`），但**没有任何地方把
「`ValueType` 变了」和「该 bump VERSION」绑在一起**。M0/M1 改 `Value.hpp` 时
必须手动记得。

### 4.2 脆弱点二：INT 常量被截断到 32 位（既有静默 bug，与 M1 无关）

```cpp
// BytecodeFile.hpp:162   写
writeU32(ofs, static_cast<uint32_t>(c.getInt()));
// BytecodeFile.hpp:238   读
v = Value::fromInt(static_cast<int64_t>(readU32(ifs)));
// Value.hpp:71
int64_t getInt() const { return as_int; }
```

`getInt()` 返回 `int64_t`，但落盘只写低 32 位。**任何 |int| ≥ 2^31 的整数字面量常量
过一遍字节码就变值。**

测试为什么全绿：所有用例都用 `--no-cache`，绕过字节码。只有真正落盘 + 再读的路径会错。

**这比 M1 里任何一项都该先修** —— 它是静默错值，且修起来只改两个数字
（`writeU32`→`writeU64` + 加一个 `writeU64`/`readU64`，`VERSION` bump）。
**按纪律我没有动**（`BytecodeFile.hpp` 不在我的允许范围，且别人在改 `Value.hpp`）。

---

## 5. 这意味着 M1 规格书 §5 要不要改

### 5.1 §5.2 `IGC` 的适用范围必须写清「仅 VM」

**三条硬理由：**

1. **依赖面。** `eko_runtime.h` 现在不 include 任何 VM 头。引入 `IGC.hpp` 等于把它
   引进**每个生成的 `.cpp`**（`NativeBackend.hpp:91` 生成的 include 只有
   `<iostream> <string> <vector>`）。现在生成的 exe 只依赖 libstdc++ + winsock；
   引入 `IGC.hpp` 会带上 `Value.hpp` / `Object.hpp` 的整个传递闭包。
   **这是 AOT 产物的依赖面变化，属于 M1 规格书必须显式声明的事。**

2. **对象表示不同，不是分配器的差别。** `EkoVec { std::vector<EkoValue> }`（24B STL
   容器）vs `ArrayObject`（GC 分配的变长手工布局）。**就算分配器统一了，容器形状
   仍不兼容** —— 这不在 M1 的范围。

3. **native 连 `marked` 都没有。** 谈不上「同步改接口」。`IGC.hpp` 里 `native` /
   `eko_runtime` / `后端` / `AOT` 四个关键词**全部 0 命中** —— 现在的实现者
   已经（不管有意还是无意）把 `IGC` 当成纯 VM 的东西了。**现在补一句文档措辞还来得及。**

### 5.2 但 native 不能不管 —— 它有一个 P0 级的独立问题

- native 侧数组/字典是**无界泄漏**（实测：20 万个 8 键 map → 184MB，严格等差）。
  这不是「设计选择」，**这是没有设计**。`eko_runtime.h:163` 把它写成「泄漏是本运行时
  一贯的约定」，但一份要跑长循环或服务化的 AOT 代码，容器无界泄漏是 P0。
- **参照物就在同一个文件里。** native 侧的**字符串已经用引用计数解决了完全相同的问题**
  （`eko_runtime.h:42-45` `EkoStr{std::atomic<long long> rc; std::string s;}`），
  并有实测数据支撑（`:82-83`、我的场景 B 净增 0.0MB）。容器可以用同一套做法：
  `EkoVec` / `EkoMap` 加 `rc`，拷贝时 `retain`，最后一个引用消失时 `delete`。
- **工作量：改 `eko_runtime.h` 一个文件**，不动 `NativeBackend.hpp` 的生成逻辑。
- **这条路与 M1 完全解耦** —— 不需要等 GC 库化，可以并行做。

### 5.3 M1/M2 已经在别的线上开工了（时机上还来得及）

`interpreter/core/` 下这些文件**已经存在且未跟踪**：

```
IAllocator.hpp  IGC.hpp  ObjectFactory.hpp  NoneGC.hpp
ArenaAllocator.hpp  GcOptions.hpp  OutOfMemoryError.hpp
```

`main.cpp:180-197` 已有 `--gc=` / `--gc <策略>` 的完整解析，且已委托给
`core/GcOptions.hpp`。也就是说 **M1 和 M2 都在做了**。

好消息是 §5.1 的第 3 条：现在的实现者已经把 `IGC` 事实上当成纯 VM 的接口，
没有把 native 卷进去。**所以这个调研结论的价值是「确认没走错」+「补文档」，
不是「拦下一次返工」。** 5 条并发 session 里没有人把 `IGC` 接到 `eko_runtime.h`。

### 5.4 建议动规格书的三处（**我没有动**）

| 位置 | 建议 | 理由 |
|---|---|---|
| §5.2 `IGC` | 适用范围写明「**仅 VM**。native 后端的 `eko_runtime.h` 走独立 `new`，不实现 `IGC`」 | §5.1 三条理由 |
| §11 表格 | A3 换成 A1，或加注「§4.2 只需低 3 位，低 16 位不是前提」 | §3 末尾的 ⚠️ |
| 新增 §8 补充 | 记下 `eko_runtime.h` 容器无界泄漏为 P0，参照 `EkoStr` 引用计数修，与 M1 并行 | §5.2 |

---

## 6. 对「两端一致」这个结论强度的影响

`doc/backend-diff-results.md:23` 的原话：

> **两个后端在能跑的用例上没有一处行为分叉。**

**这个结论本身仍然成立** —— 它测的是 stdout，stdout 一致就是 stdout 一致，
本轮实测没有推翻它任何一个字。

**但它有一个未被声明的边界，而这个边界正好是本轮的产出：**
**「行为分叉」的定义里不含内存行为。**

具体说：

- 现有 73 个 golden 用例**没有一个测内存**。没有峰值内存断言，没有长循环，
  没有 `test_leak.eko`。所以「无分叉」这句话在「内存回收」这一维上是
  **空洞为真** —— 不是「两端一致」，是「这一维根本没测」。
- 本轮 §1.6 的对照就是一个可以写进测试用例的真实分叉：
  **stdout 逐字节相同，峰值内存 106 MB vs 183 MB。**
- 方向上，这次是 **native 更差**（VM 有 GC，native 容器没有）。
  `backend-diff-results.md:21` 归类是「两端一致但**共同错**，抓到 3 个」。
  本轮找到的是**第 4 类：两端一致但不等价**（stdout 一样、代价不同）。
  它比「共同错」更难发现，因为差分工具对它是**绿的**。

**建议的措辞降级**（不改原文件，供文档负责人决定）：

> 原：在能跑的用例上没有一处行为分叉。
> 改：在能跑的用例上，**可观测 stdout** 没有一处分叉。
> 　　**内存行为已知、未测、且有分叉**（native 侧容器无界泄漏，§8）。

---

## 7. 自曝：我自己的探针先造了假结论

**第一版探针 `probe.cpp` 和 `layout.cpp` 里预先写了结论文字**
（「A2 成立」「INT 恰好对 / BOOL 变 STR」），实测数据与那些文字**不符**：

- `probe.cpp` 打了 1,999,540 条「低位非零」，然后结论行硬写「A2 成立」。
- `layout.cpp` 预写「INT 42 的 tag 恰好是 1，对」；实测 `tag=42`，**越界**。

**这是同一个错误模式**（和已查出的 `mkexpected.py` 同义反复生成 golden、
`run_all_expected.py:13-14` 那条假 docstring 一样）：
**把预设结论写进输出，数据不符也不改。**

补救：`layout2.cpp` / `a2check.cpp` 重做成**数据驱动**版本 ——
结论行用 `if (bad2 == 0) ... else ...` 由实测值决定，不预设任何结论。
本文档里凡是「实测」字样的数字都来自数据驱动的探针；凡是引用源码自述的地方
都标了行号，可自行核对。

（`probe.cpp` 保留了，因为它仍然有效地测了 `sizeof` / `offsetof` / 枚举数值；
`layout.cpp` 和 `leak_probe.cpp` 已删。）

---

## 8. 附：探针清单与复现方法

全部在 `build\agent-nativemem\`（`.gitignore:1` 忽略，不进版本控制）：

| 文件 | 测什么 | 编译 / 跑 |
|---|---|---|
| `probe.cpp` | `sizeof` / `offsetof` / 枚举数值的两侧对照 | `g++ -std=c++17 -O2 -Iinterpreter -o probe.exe probe.cpp` |
| `a1check.cpp` | A1 `alignof(Object) >= 8`（`static_assert` 编译期判定） | `g++ -std=c++17 -Iinterpreter -o a1check.exe a1check.cpp` |
| `a2check.cpp` | A3 低 16 位，4 种分配方式 + 栈地址 | `g++ -std=c++17 -O2 -o a2check.exe a2check.cpp` |
| `layout2.cpp` | `Value` 字节按 `EkoValue` 重新解释（纯数据） | `g++ -std=c++17 -O2 -Iinterpreter -o layout2.exe layout2.cpp` |
| `mem_probe.cpp` | **include 真实 `eko_runtime.h`** 的 RSS 曲线（3 场景） | `g++ -std=c++17 -O2 -o mem_probe.exe mem_probe.cpp -lws2_32 -lpsapi` |

端到端对照（`mem_probe` 之外）：

```
# 造 20 万次 map 的程序（UTF-8 无 BOM）
#   for i := 0; i < 200000; i++ { m := {"k1":1,...,"k8":8}; a = a + len(m) }
interpreter\ekoc.exe --no-cache                                  prog.eko   # VM
interpreter\ekoc.exe --no-cache --target=native --artifacts <d> prog.eko   # 编译
<d>\prog.native.exe                                               # 测峰值工作集
```
