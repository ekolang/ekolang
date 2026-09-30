# M1 §5.4 交付报告：解耦 `Object.hpp` 与 GC 具体类型

> 作者：M1-对象工厂线　日期：2026-09-30
> 基线：`ai/20260930-204257-struct-chan-audit` = `186795f`
> 负责范围：规格书 §2.2 耦合 2 + §5.4
> 本文所有数字、行号、返回码均来自实测；未实测的推断一律标注「推断」。

---

## 1. 结论摘要

| 项 | 结果 |
|---|---|
| `grep -c "GarbageCollector" interpreter/core/Object.hpp` | **0** |
| `grep -c "GarbageCollector" interpreter/core/ObjectFactory.hpp` | **0** |
| 改动文件 | `interpreter/core/Object.hpp`（+23 / -10）、`interpreter/core/ObjectFactory.hpp`（新增 8713 B / 168 行） |
| 共享仓库现在能编译吗 | **不能**。`TypeChecker.hpp`（别的 session 在改）有 6 个错误；一旦它修好，**编译会过、链接会炸**，缺 `ObjectFactory.hpp` 的 include，见 §3.4 |
| 决定性复验（当前树 + 推荐补丁 + GC.hpp 适配） | 编译 `rc=0 / error=0`，**73 passed / 0 failed** |
| 重复注册能否变成编译错误 | 在工厂内**能**（实测报错）；在 VM 侧**不能**，且在我的文件范围内**可证不可能**，见 §4.3 |

一句话：**解耦完成，硬指标达标，行为不变有实测依据；但还需要 GC 那条线落地三处改动
（删旧定义 / 让 GC 实现 IGC / 补 include）才能构建，这是设计上的必然，不是缺陷。
其中「补 include」最容易被漏掉，因为它在 `-fsyntax-only` 下完全隐形。**

---

## 2. 改了什么

### 2.1 `interpreter/core/Object.hpp`（修改，+23 / -10）

GC 接入点从「前向声明 GC 的具体实现类」改成「前向声明接口」：

| 行 | 内容 |
|---|---|
| 40-52 | 改写的说明注释（为什么不写具体类名、为什么工厂要搬走、旧注释指向不存在的 `core/Object.cpp`） |
| **53** | `class IGC;`（原为 `class GarbageCollector;`） |
| **93** | `static StringObject* create(const char* str, uint32_t len, IGC* gc);` |
| **94** | `static StringObject* create(const char* str, IGC* gc);` |
| **158** | `static ArrayObject* create(uint32_t cap, IGC* gc);` |
| **215** | `static MapObject* create(uint32_t bucket_cap, IGC* gc);` |

文件仍是**纯 CRLF、无 BOM、UTF-8 解码通过**（24697 B）——`edit` 工具没有破坏原有换行符。

> 顺带核实并修正了一条错注释：旧注释说三个工厂的定义在 `core/Object.cpp`。
> **该文件不存在**（实测 `os.path.exists` = False），定义当时实际在 `vm/GC.hpp` 尾部。

### 2.2 `interpreter/core/ObjectFactory.hpp`（新增）

| 行 | 内容 |
|---|---|
| 1-27 | 文件头说明：为什么从 `Object.hpp` / `GC.hpp` 搬出来 |
| 59 | `struct ObjectRegistrar` —— 全代码库唯一的注册通道 |
| 81 | `static void registerOnce(IGC& gc, Object* obj)`（**private**） |
| 92 | `gc.registerObjectLocked(obj);` —— **全文件唯一一行真正调用注册原语的代码** |
| 96-98 | `friend class ::StringObject / ::ArrayObject / ::MapObject` |
| 111 / 126 / 130 / 149 | 四个工厂实现（`StringObject` ×2、`ArrayObject`、`MapObject`） |

`registerObject` 这个子串在文件里出现 6 次，其中**代码只有第 92 行那一次**，其余 5 次（34、38、40、55、56 行）
是解释这个坑的注释。

文件为**纯 LF、无 BOM、UTF-8 解码通过**——`check-encoding.ps1` 对 `.hpp` 期望的就是 LF。

---

## 3. 依赖与待接线（三处，都不在我独占的文件里）

> **状态更新（写完报告后又核了一次）**：GC 那条线在这期间已经动了 ——
> `GC.hpp` 缩成门面、`GarbageCollector` 变成 `using GarbageCollector = HeapGC;`、
> 4 个旧工厂定义已删、自己的 `OutOfMemoryError` 已删。
> 所以 §3.1 的 4 条错误**已经不存在**，`g++ -fsyntax-only` 只剩 `TypeChecker.hpp` 的 6 个错误（别人的在制品）。
> **但新的链接面缺口 §3.4 是新出现的，而且更要紧。**
> 下面三小节按当时的实测记录，状态以 §7 的表为准。

共享仓库当前 `g++ -fsyntax-only interpreter\main.cpp` 报 **31 个错误**（实测）。
逐条归因后只有两类，**全部是本改动的预期连带后果**：

### 3.1 第一类：4 条 —— `GC.hpp` 尾部的旧工厂定义还在

```
interpreter/vm/GC.hpp:324: error: no declaration matches
    'StringObject* StringObject::create(const char*, uint32_t, GarbageCollector*)'
interpreter/vm/GC.hpp:339: 同上（无 len 重载）
interpreter/vm/GC.hpp:343: error: no declaration matches
    'ArrayObject* ArrayObject::create(uint32_t, GarbageCollector*)'
interpreter/vm/GC.hpp:362: error: no declaration matches
    'MapObject* MapObject::create(uint32_t, GarbageCollector*)'
```

**GC.hpp 那条线只要删掉这 4 个定义（它们已在 `ObjectFactory.hpp` 里）就消失。**

### 3.2 第二类：27 条 —— VM 侧调用点暂时找不到匹配重载

31 条错误里的另外 27 条**全部**落在 `VM.hpp`(7) 和 `VMOptimized.hpp`(20)，去重后只有 5 种形态：

```
x10  invalid conversion from 'GarbageCollector*' to 'uint32_t' {aka 'unsigned int'} [-fpermissive]
x8   no matching function for call to 'ArrayObject::create(uint32_t, GarbageCollector*)'
x5   no matching function for call to 'MapObject::create(int, GarbageCollector*)'
x3   no matching function for call to 'StringObject::create(char*, uint32_t, GarbageCollector*)'
x1   no matching function for call to 'ArrayObject::create(int, GarbageCollector*)'
```

根因单一：`Object.hpp` 现在要 `IGC*`，而 `GarbageCollector` **还没有继承 `IGC`**。
一旦 GC 那条线让具体 GC 实现 `IGC`，派生到基类的转换成立，这 27 条**自动全部消失**。

**VM 侧带 gc 参数的工厂调用点恰好也是 27 处，与 27 条错误一一对应**（每处 1 条）：

| 文件 | 调用点数 | 行号（快照） |
|---|---|---|
| `interpreter/vm/VM.hpp` | 7 | 803、850、881、922、977、988、1049 |
| `interpreter/vm/VMOptimized.hpp` | 20 | 805、903、1395、1444、1498、1557、1623、1636、1723、2070、2114、2195、2206、2221、2252、2281、2318、2332、2395、2461 |

这 27 处的源码**一个字都不用改**。

### 3.3 我额外需要的第三个东西：注册入口（§5.2 草案的缺口）

规格书 §5.2 的 `IGC` 草案**完全没有注册方法**。对象工厂必须把新对象挂进 GC 的链表，
否则新对象永远不可达、也永远不被回收——**接口里没有这个方法，工厂就无法工作**。
实测：用别人真实建好的 `IGC.hpp` 编译我的 `ObjectFactory.hpp`，**恰好只有 1 个错误**：

```
interpreter/core/ObjectFactory.hpp:92:12: error:
    'class IGC' has no member named 'registerObjectLocked'
```

其余全部对得上：`IGC` 在全局作用域（与我的前向声明一致）、`IAllocator::alloc(std::size_t)`
（与 `gc->alloc(total)` 一致）。补丁见 §6.1。

### 3.4 【最优先】没有任何文件 include `ObjectFactory.hpp` —— 链接期必炸

GC 那条线把 `GC.hpp` 缩成了门面（实测 13383 B → **2460 B**），现在它只剩：

```cpp
#include "../core/HeapGC.hpp"
#include "../core/IGC.hpp"
#include "../core/IAllocator.hpp"
#include "../core/OutOfMemoryError.hpp"
#include "../core/Object.hpp"
using GarbageCollector = HeapGC;
```

**它没有 include `ObjectFactory.hpp`。** `GC.hpp:18-20` 那段提到「已在 core/ObjectFactory.hpp」的文字是**注释**，
不是 include 指令——我第一遍 grep 就是被这个坑到的。全仓库 `#include` 指令里
`ObjectFactory.hpp` 出现 **0 次**；`g++ -H` 在 `main.cpp` 的 include 图里也只出现 **0 次**。

**后果是 `-fsyntax-only` 看不见、只有链接期才炸的东西**：

```
编译（只有 Object.hpp 的声明）           rc=0   诊断 0 条     <- 声明够编译
链接（没有工厂定义）                     rc=1   undefined reference × 3
    undefined reference to `MapObject::create(unsigned int, IGC*)'
    undefined reference to `ArrayObject::create(unsigned int, IGC*)'
    undefined reference to `StringObject::create(char const*, IGC*)'
```

（探针只调了 3 个重载，所以出 3 个符号；第 4 个
`StringObject::create(char const*, unsigned int, IGC*)` 同理。）

**修法**：在 `GC.hpp` 的 include 块里补一行

```cpp
#include "../core/ObjectFactory.hpp"   // 带 gc 重载的 create 实现（声明在 core/Object.hpp）
```

补了之后会立刻撞上 §3.3 那个缺口（`IGC` 没有 `registerObjectLocked`），
所以**这两件事必须一起做**，否则从「链接失败」变成「编译失败」。

> 这个缺口正好是「`-fsyntax-only` 通过 ≠ 能构建」的典型：我在本轮复验台里就踩过一次
> 失败构建 + 残留旧 exe 导致测试假绿的坑（§5.2）。**判断能不能构建，只能看真实
> `-o exe` 的 rc 和 exe 的 mtime 前进。**

---

## 4. 设计说明：为什么重复注册不可能发生

### 4.1 现状：靠注释防，而且注释已经失效

`VMOptimized.hpp:2054` 留着一段 16 行警告：

> 注意：**不要**在这里再调 `gc.registerObject(arr)`。`ArrayObject::create(cap, &gc)` 内部已经注册过……

`test/test_multi_return.eko` 就是这个坑的回归测试，文件开头自述（实测原文）：

```eko
// test_multi_return.eko —— 多返回值（`return a, b`）回归测试
//
// 这条路径此前会堆损坏（exit 0xC0000374），且全仓库无任何测试覆盖它。
// 根因：op_multi_return 对 ArrayObject 重复 gc.registerObject，头插两次
//      使 GC 链表自环，sweep 对同一块内存 delete[] 两次。
//      详见 VMOptimized.hpp op_multi_return 的注释。
```

注释防不住的原因是结构性的：它是一句**可以被复制、粘贴、误加的语句**，
而下一个人改那行时不会去读 20 行之外的警告。

### 4.2 我的做法：把「注册」从一条语句变成一个类型

`ObjectRegistrar::registerOnce` 是 `private`，只 `friend` 了三个自己分配自己的工厂函数。
于是 VM 侧即使 `#include` 了 `ObjectFactory.hpp`，**也构造不出调用它的资格**。

**实测（反向测试 1）**：让一段模拟 VM 侧代码调 `eko::detail::ObjectRegistrar::registerOnce(gc, arr)`：

```
probe.cpp:4:47: error: 'static void eko::detail::ObjectRegistrar::registerOnce(IGC&, Object*)'
    is private within this context
```

`rc=1`。**这就是「重复注册变成编译错误」的确切形态**，不是设计意图而是实测输出。

### 4.3 为什么「VM 侧 `gc.registerObject(...)` 变成编译错误」在我的文件范围内可证不可能

这一条必须说清楚，否则容易被误读成「本方案已经彻底封住了」。

VM 现有的 27 处工厂调用点都是这个形状（§3.2 的表）：

```cpp
MapObject* obj = MapObject::create(16, &gc);   // 拷贝初始化
arr->elements[i] = vals[i];                   // 需要 operator->
Value::fromObject(static_cast<void*>(arr));   // 需要 static_cast
```

要让这些**我无权修改**的调用点继续编译，工厂的返回类型必须能**隐式**转成 `MapObject*`。
而任何能隐式转成 `MapObject*` 的类型，也必然能隐式转成 `Object*`
（一次用户定义转换 + 标准派生到基类转换）。所以：

> 只要 VM 手里有一个 `MapObject*`，`gc.registerObject(thatPointer)` **必然编译通过**。

把隐式转换改成 `explicit` 可以让 `registerObject(handle)` 报错，但会**打断上面那 27 处调用点**——
而它们在 VM 独占文件里。**结论：编译期封存只能封住「工厂的注册通道」，封不住「VM 直接调 GC 的注册原语」。**

后者要封死需要两步，都在别人文件里：

1. `IGC` 上把注册原语降为 `protected` + 只 `friend ObjectRegistrar`（§6.1），
   `public` 版本移除或收窄；
2. VM 侧那 6 处调用点改为经由工厂/注册通道（M1-D，不是我独占文件）。

规格书 §5.4 的硬指标「`VMOptimized.hpp` 里 `registerObject` 出现 0 次」属于第 2 步。

**当前快照**（实测，仅作记录，因为别的 session 也在动这两个文件）：

| 文件 | 真实调用点 | 行号 |
|---|---|---|
| `interpreter/vm/VMOptimized.hpp` | 4 | 560、576、2517、2527（另 2054 是警告注释本身） |
| `interpreter/vm/VM.hpp` | 2 | 217、226 |

这 6 处注册的是 `new` 出来的对象（`FunctionObject` / `ClosureObject`）或从 `Value` 取出的对象，
**不是工厂产物**，所以本来就需要另一条注册路径——它们不是「重复注册」，但需要一并纳入封存。

> 行号是快照，不是稳定值。别的 session 正在改这两个文件，
> 下面两行的行号与 §3.2 表中的调用点行号就是从同一次测量里取的，中途已经漂过一轮。

### 4.4 兜底：把静默堆损坏变成当场中止

`registerOnce` 在注册前判一次 `obj->next != nullptr`（头插语义下等价于「已挂链」），
非空就打印中文说明并 `abort()`。理由是重复注册的代价不是「多回收一次」，
而是链表**成环**后遍历绕回已 `delete[]` 的节点——§5.3 有实测。

---

## 5. 验证

### 5.1 硬指标

```
grep -c "GarbageCollector" interpreter/core/Object.hpp         = 0    PASS
grep -c "GarbageCollector" interpreter/core/ObjectFactory.hpp  = 0    PASS
```

> 踩过的坑：这条指标对**注释**同样生效。我第一版把指标本身抄进了注释
> （`grep -c "GarbageCollector" ObjectFactory.hpp == 0`），计数立刻变成 3。已改写措辞。

`check-encoding.ps1 -Root ekolang` → `exit=0`（与改动前基线一致，174 条换行 advisory 为非阻塞）。

### 5.2 决定性复验：当前共享树 + 我的两个文件 + §6 补丁 → 73/0

方法：**复制整棵树到 `%TEMP%` 的副本**，所有适配只在副本里做，共享仓库一个字节不动。
用**别人真实写好的** `IGC.hpp` / `IAllocator.hpp`，不用我自己的脚手架。

| 步骤 | 结果 |
|---|---|
| 副本加上 §6.1 的 IGC 补丁 | — |
| 副本适配 `GC.hpp`（删 4 定义 + 实现 IGC + 去重 `OutOfMemoryError`） | — |
| `g++ -std=c++17 -O2 …` | **`rc=0`，`error=0`** |
| 新 exe | 1244976 B，`sha256=d68bc8e2fa51bd42…` |
| `python test\run_all_expected.py` | **`73 cases: 73 passed / 0 failed`** |

改动前的基线同样是 `73 passed / 0 failed`。

**另外两个独立佐证：**

1. **工厂体归一化逐字对照**：把 `186795f:interpreter/vm/GC.hpp` 尾部的旧实现与新 `ObjectFactory.hpp`
   做归一化对照（去掉注释、`allocateRaw`→`alloc`、注册调用、GC 具体类名→`IGC` 四类差异），
   结果**完全一致**，差异只有切到文件末尾多出的 `#endif`。分配→初始化→注册的顺序与副作用逐条相同。
2. **没有陈旧 exe 造成的假绿**：第一版验证台踩过这个坑——`g++` 失败但副本里残留旧 `ekoc.exe`，
   测试跑的是基线二进制却显示 73/0。修正后验证台**先删 exe，构建后校验 exe 的 mtime/sha 前进**，
   构建失败则**拒绝跑测试**。

### 5.3 重复注册的三种情形（全部实测）

用 `#define private public` 强行打开封存来驱动检查（模拟「封存到位之前」的历史状态）。
构造不同形态的重复注册，看实际后果：

| 情形 | 构造 | 实测返回码 | 含义 |
|---|---|---|---|
| **A** | 先建一个对象占掉「首个」，再重复注册**第二个** | `3221226505` = `0xC0000409` | **`abort()` 生效**，stderr 打出中文说明 |
| **B** | 直接重复注册**该 GC 的第一个对象** | `3221226356` = `0xC0000374` | **检查漏过** → 自环 → 堆损坏 |
| **C** | 先建 2 个，再重复注册**夹在链中间**的那个 | `3221226356` = `0xC0000374` | 形成长度 2 的环 → 堆损坏 |

情形 A 的 stderr 原文：

```
[eko] FATAL: ObjectFactory: 重复注册 —— 对象 0000016cfcc49040 的 next=0000016cfcc51f90 非空，
       说明它已经在 GC 链表里了。
       工厂内部已注册过，不要再调一次注册原语。
       继续下去链表会出现自环，sweep 时对同一块内存 delete[] 两次。
```

**三个必须如实说明的点：**

1. **检查有实测出来的残余漏洞。** 情形 B：如果对象是该 GC 注册的**第一个**对象，
   第一次注册后 `next` 仍是 `nullptr`，第二次调用**判不出来**。这不是推测，是跑出来的。
   权威判据必须放在能看到链表头的注册原语内部（§6.2 的 4 行）。
2. **是「成环」不只是「自环」。** 情形 C 的环长为 2。旧注释只说了自环，
   实际覆盖面更广。两种都表现为 Windows 堆损坏 `0xC0000374`。
3. **兜底不是主防线。** 封存（§4.2 的编译错误）才是主防线；这个检查的价值在于
   把封存到位之前、或首对象这种边角情况，从「几百行之后的 `0xC0000374`」变成**当场的中止**。

---

## 6. 交接：需要别人落地的改动

### 6.1 `core/IGC.hpp`（接口线，约 8 行）

`IGC` 是全局作用域的类（实测 `IGC.hpp:20` 为 `class IGC : public IAllocator`，文件内无 `namespace`），
与 `Object.hpp:53` 的前向声明一致，**这点无需改动**。需要新增两处：

```cpp
// (a) 放在 class IGC 之前 —— friend 一个带命名空间的类型必须先前向声明，
//     否则报 'friend declaration does not name a class or function'（实测踩过）。
namespace eko { namespace detail { struct ObjectRegistrar; } }

class IGC : public IAllocator {
    // ... 现有内容 ...
    virtual const Stats& stats() const = 0;

protected:
    // ==== ObjectFactory 需要的注册入口（ObjectFactory.hpp:92）====
    // 必须是 protected + friend，不能是 public：public 等于把「重复注册」
    // 继续交给纪律管，而它已经被踩过一次（见 VMOptimized.hpp:2054 的警告注释）。
    // 注意 struct Object：IGC.hpp 不 include Object.hpp，靠 Value.hpp 的前向声明。
    virtual void registerObjectLocked(struct Object* obj) = 0;
    friend struct eko::detail::ObjectRegistrar;
};
```

**必须是 `protected` 而不是 `public`**，理由见 §4.2/§4.3：`public` 的注册原语等于什么都不封。

> 复验台里加上这 8 行之后，整个工程 `rc=0 / error=0 / 73 passed`，所以这段补丁本身是验证过的。

**命名说明**：我用的名字 `registerObjectLocked` 是提议。`core/NoneGC.hpp`（接口线已写好）
里那个叫 `registerObject`，而且是 **`public`、`protected` 段不存在**。若接口线想沿用
`registerObject` 这个名字，改我这边是一个 token 的事，但**访问级必须改成 `protected`**，否则封存失效。

### 6.2 `vm/GC.hpp`（GC 线）

四件事，前三件 §3 已列：

1. **删掉尾部 4 个工厂定义**（`GC.hpp:324` / `339` / `343` / `362`），它们已在 `ObjectFactory.hpp`。
2. **让具体 GC 继承 `IGC`** 并实现纯虚接口；补 `#include "../core/ObjectFactory.hpp"`。
3. **删掉 `GC.hpp` 自己那份 `OutOfMemoryError`**，改用 `core/OutOfMemoryError.hpp`。
   这一点接口线**已经预警过**：`core/OutOfMemoryError.hpp:30-31` 写明了两边同时 include 会
   `redefinition of 'struct OutOfMemoryError'`，`:38` 直接写「删掉 `vm/GC.hpp` 里那份」。
   实测确认这是真实错误。
4. **补前置条件检查（4 行）**，堵住 §5.3 情形 B 的残余漏洞：

```cpp
void HeapGC::registerObjectLocked(Object* obj) {
    // ObjectFactory.hpp:81 那一侧只判得出「非首个对象」的情形；
    // 「已挂链」的权威判据在这里 —— 只有这里能看到链表头。
    if (obj->next != nullptr) {                 // ← 头插语义下 next!=nullptr 即已挂链
        std::fprintf(stderr, "[eko] FATAL: HeapGC::registerObjectLocked: %p 的 next=%p 非空，"
                             "它已在对象链表里 —— 重复注册。\n",
                     (void*)obj, (void*)obj->next);
        std::abort();
    }
    obj->next = objects_head;  objects_head = obj;  ++st_.objects_alive;
}
```

---

## 7. 给其他线的发现

### 7.1 GC 那条线已经采纳的部分（好消息）

`core/HeapGC.hpp:383` 实测已出现：

```cpp
void registerObjectLocked(Object* obj) { registerObject(obj); }
```

即**接口线采纳了我提议的名字**，而且 `HeapGC.hpp:374-381` 的注释自述：

> ObjectFactory.hpp:92 的注册入口，语义与 registerObject 完全相同。
> …private + friend ObjectRegistrar，而 VM 侧还有 6 处 gc.registerObject(...)
> ⚠️ 另：IGC.hpp 目前**没有**声明 registerObjectLocked，…

也就是说剩下的就是 §6.1 那一步：把声明加到 `IGC` 上并设成 `protected + friend`。

### 7.2 发现清单

| # | 发现 | 归属 | 证据 |
|---|---|---|---|
| 1 | **没有任何文件 include `ObjectFactory.hpp`** → 链接期 undefined reference × 3 | GC 线 | §3.4，`-H` 与链接实测 |
| 2 | `IGC` 草案没有注册入口，工厂无法工作 | 接口线 | 用真实 `IGC.hpp` 编译我的文件，恰好 1 个错误 |
| 3 | `GarbageCollector` 的成员变量 `stats` 与 `IGC::stats()` **同名冲突** | GC 线 | 复验台首版编译报 `conflicts with a previous declaration`；必须改其中一个名字 |
| 4 | `NoneGC::registerObject` 是 `public`、无 `protected` 段 | 接口线 | 若沿用此形状，§4.2 的封存失效 |
| 5 | `OutOfMemoryError` 双份定义 | GC 线 | `OutOfMemoryError.hpp:30-31` 已预警，`:38` 已指明删哪份（**已修**） |
| 6 | `Object.hpp` 旧注释指向不存在的 `core/Object.cpp` | 已在本报告中修正 | `os.path.exists` = False |
| 7 | `friend` 带命名空间的类型需先前向声明 | 接口线 | 不加会报 `'eko' has not been declared` / `friend declaration does not name a class`（实测） |
| 8 | `compiler/TypeChecker.hpp` 有 6 个编译错误（重定义等），是当前共享树唯一的编译阻塞 | 另一条 session | `g++ -fsyntax-only` 实测，全部错误在 `TypeChecker.hpp`，**与本线无关** |

**并发状态提醒**：写这份报告期间，共享仓库里同时有别的 session 在做 M0/M2、GC 线、类型检查线，
`git status` 里除我这三个文件外还有 14 个已改文件 + 17 个新增文件。
`interpreter/core/` 下在 20:52-20:58 之间批量出现过 `IAllocator.hpp` / `IGC.hpp` / `NoneGC.hpp` /
`GcOptions.hpp` / `ArenaAllocator.hpp` / `OutOfMemoryError.hpp` / `HeapGC.hpp`
（其中 `HeapGC.hpp` 一度出现后被搬走、写这份报告时又出现，且已从 0 涨到 19658 B）。
`IGC.hpp` 从 9507 B 缩到 5573 B。**上面所有「现状」都是快照，不是稳定状态。**

---

## 8. 我没有验证的（明确边界）

1. **共享仓库本身没有跑过测试，也没有跑过完整链接。** `-fsyntax-only` 现在只被
   `TypeChecker.hpp` 的 6 个错误（别人的在制品）挡着；我**没有**能力在共享树上验证
   「加完 include + 加上 IGC 注册声明之后能出 exe」——那两处改动不在我独占文件里。
   我能给的替代证据是 §5.2 的决定性复验（等价树 + 同样的补丁 = `rc=0` + 73/0）和
   §3.4 的链接面实测（证明缺 include 会出哪 3 个 undefined 符号）。
   §8.4 说的「native 后端未验证」也是同理。
2. **native 后端未验证。** §5.2 的复验与 `run_all_expected.py` 走的是默认 VM 路径。
3. **`NoneGC` / `ArenaAllocator` 路径未验证。** 这两个实现尚未接线，
   它们的 `alloc` 语义（尤其是是否在 `alloc` 里就完成注册）与工厂的假设是否一致，我没有核对。
4. **VM 侧 6 处调用点未改动。** 属 M1-D。特别是 `FunctionObject` / `ClosureObject`
   这两个类型**目前没有带 GC 参数的 `create` 重载**，它们的注册仍靠 `new` + 手工 `registerObject`；
   要彻底封存，得先给它们也加工厂——那是 M1-D 的活。
5. **`registerObjectLocked` 的最终命名未定。** 见 §6.1。若接口线改名，我这边要跟着改一个 token。
6. **多线程 / 并发注册未验证。** `registerOnce` 自身无状态（判据只读被传入对象的字段），
   但「首个对象」那个漏洞在线程并发下会更宽。这超出本轮范围。

---

## 附：本次验证用到的可复现命令

```powershell
# 硬指标
Select-String -Path interpreter\core\Object.hpp -Pattern 'GarbageCollector' -AllMatches | Measure-Object | % Count   # -> 0
Select-String -Path interpreter\core\ObjectFactory.hpp -Pattern 'GarbageCollector' -AllMatches | Measure-Object | % Count  # -> 0

# 用真实接口编译 ObjectFactory.hpp（只需看到那 1 个错误）
g++ -std=c++17 -fsyntax-only -Iinterpreter <(echo '#include "core/ObjectFactory.hpp"')   # 实际用临时 .cpp 文件

# 整树编译错误归因
g++ -std=c++17 -fsyntax-only -Iinterpreter interpreter\main.cpp

# 编码检查
powershell -File C:\poject\litematica-preview\tools\check-encoding.ps1 -Root C:\poject\litematica-preview\ekolang

# 测试
python test\run_all_expected.py
```