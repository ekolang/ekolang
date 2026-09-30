# M1 接口交付：`IAllocator` / `IGC`

> 负责范围：规格书 §3.3（为什么 IAllocator 和 IGC 要分离）、§5.1、§5.2
> 基线：`ai/20260930-204257-struct-chan-audit` = `186795f`
> 日期：2026-09-30
> 性质：**纯增量**。只新建 3 个头文件 + 本文档，未改动任何现有文件。

---

## 0. 交付清单

| 文件 | 性质 | 说明 |
|---|---|---|
| `interpreter/core/OutOfMemoryError.hpp` | 新建 | 拆出的异常类型，切断循环依赖。**含迁移期硬警告** |
| `interpreter/core/IAllocator.hpp` | 新建 | 内存供给接口（§5.1）+ 契约 |
| `interpreter/core/IGC.hpp` | 新建 | 可达性接口（§5.2）+ `markValue` 语义决策 |
| `doc/m1-interfaces.md` | 新建 | 本文档 |

两个接口头是**纯接口声明，不含任何实现**（无算法、无数据成员、无策略）。
唯一的非虚代码是 `IAllocator::collectIfNeeded()` 的默认空实现
（规格书 §5.1 草案即如此），它服务于「arena 无 GC 时无需写任何东西」这一目标。

---

## 1. 依赖图（实测，非推演）

```
core/Value.hpp                 仅 <cstdint> <cstring>，零项目依赖
     │  (已实测：Project 头闭包起点)
     ▼
core/OutOfMemoryError.hpp      仅 <stdexcept> <string> <cstddef>
     │                         ← 为切断 IAllocator → vm/GC.hpp 的环而拆出
     ▼
core/IAllocator.hpp            ★ 本次交付
     │
     ▼
core/IGC.hpp                   ★ 本次交付
     │
     ▼
core/HeapGC.hpp                实现（M1-B 的活，本任务不涉及）
     │
     ▼
core/ObjectFactory.hpp
```

### 1.1 实测证据（不是"看代码觉得"）

用预处理器导出 include 闭包后去重，**项目头只有 4 个**：

```
$ g++ -std=c++17 -Iinterpreter -E test/m1_dep_probe.cpp
项目头 include 闭包（完整、去重）:
  interpreter/core/IAllocator.hpp
  interpreter/core/IGC.hpp
  interpreter/core/OutOfMemoryError.hpp
  interpreter/core/Value.hpp
违规（Object.hpp / GC.hpp 进入闭包）: 0 处
```

`Object.hpp`（23 KB 对象模型）与 `vm/GC.hpp`（13 KB 具体 GC）**都没有进入闭包**。
任务书里「如果发现 IAllocator.hpp 被迫 include Object.hpp，那是设计失败」——
**没有发生**，这一点是被实测排除的，不是被假设的。

> 插一句踩坑记录：我第一次的正则写成 `GC\.hpp`，结果 `I**GC**.hpp` 被子串命中，
> 报了 10 处"违规"。改用词边界 + 只匹配 include 标记行后才是 0。
> 报告依赖闭包时这类假阳性很常见，别直接采信第一条 grep。

---

## 2. `OutOfMemoryError` 归属决策

### 2.1 问题

任务书指出这是循环依赖：`GC.hpp` 包含 `Object.hpp`，而 `Object.hpp` 将要包含
`IAllocator.hpp`；若 `IAllocator.hpp` 为拿 `OutOfMemoryError` 去包含 `GC.hpp`，就成环。

我先读了 `GC.hpp` 确认依赖方向，实测到两个决定性事实：

1. **`GC.hpp` 不在 `interpreter/core/`，而在 `interpreter/vm/`。**
   位置本身就在提示"这是 VM 的东西，不是 core 的东西"。

2. **`OutOfMemoryError`（`GC.hpp:14-20`）对项目头零依赖**——
   它只需要 `<stdexcept>` / `<string>` / `size_t`。

第 2 条是关键：这个类型**本来就不依赖任何项目头**，它待在 `vm/GC.hpp` 里
纯属历史偶然（它被塞进了"GC 的头"，因为当时只有 GC 用它）。
所以拆出去**不需要任何重构**，只是搬家。

### 2.2 决定：拆到 `interpreter/core/OutOfMemoryError.hpp`

`IAllocator.hpp` 无条件包含它。`IAllocator.hpp` 位于依赖链第 2 层，
`OutOfMemoryError.hpp` 只依赖标准库，因此不引入任何环。

### 2.3 ⚠ 我制造了一个必须在接线时消除的硬错误（必须让 M1-B 知道）

任务限定"不改动任何现有文件"，所以 `GC.hpp:12-20` 那份拷贝**我删不掉**。
结果是迁移期存在重复定义，我实测确认它是**硬错误**而非警告：

```
$ g++ -std=c++17 -fsyntax-only -Iinterpreter test/m1_odr_probe.cpp
interpreter/vm/GC.hpp:14:8: error: redefinition of 'struct OutOfMemoryError'
interpreter/core/OutOfMemoryError.hpp:45:8: note: previous definition of 'struct OutOfMemoryError'
exit=1
```

**这不是理论风险，接线的第一步就会撞上**：因为 `Object.hpp`、`VMOptimized.hpp`
都包含 `GC.hpp`，一旦有人把 `IGC.hpp` 引进 VM 头的 include 链，
第一个受影响的翻译单元就会报这个错。

**唯一的收口办法**（属于 §5.4 的改动范围，`GC.hpp` 本来就要改）：

> 删除 `interpreter/vm/GC.hpp` 的第 12-20 行（含中文注释与整个 `struct`），
> 替换为 `#include "../core/OutOfMemoryError.hpp"`。

**这一步是行为中性的**，我逐字比对过 message 字面量：

```
GC.hpp  : ': std::runtime_error("OutOfMemory: requested " + std::to_string(requested) +'
新头    : ': std::runtime_error("OutOfMemory: requested " + std::to_string(requested) +'
逐字相同: True
```

所以 `VMOptimized.hpp:2798` 的 `"RE_RUNTIME: " + e.what()` 输出不会变，
`73 passed / 0 failed` 不受影响。

在上述删除完成之前，**不要**把 `OutOfMemoryError.hpp` 引入任何会被 `GC.hpp`
同时包含的头。这个警告也写在了头文件里（`OutOfMemoryError.hpp:22-38`），
以免后来者只看代码不读文档。

### 2.4 考虑过但否决的替代方案

| 方案 | 否决理由 |
|---|---|
| 在 `IAllocator.hpp` 里前向声明 `struct OutOfMemoryError;` | 零破坏，但**与本轮立意冲突**。`NoneGC`（§6.2，"几十行代码"）为了抛这个异常就得 `#include vm/GC.hpp`，进而拖进 23 KB 的 `Object.hpp`。GC 库化却让 GC 库依赖 VM 的头，是本末倒置 |
| 放进 `Value.hpp` | `Value.hpp` 是依赖链最底层，而异常类型不属于值表示层；且 M0 那条线正在改 `Value.hpp`（清 BOM），不能碰 |
| 放进 `IAllocator.hpp` 自身 | 语义错位：一个"内存分配"的头不该拥有全局 OOM 异常的类型定义，且 `IGC.hpp` 也要用它，会造成 `IGC → IAllocator` 的隐式耦合 |

---

## 3. `markValue` 语义决策：**选解法 A**

> **A：`markValue` 只入标记，工作栈由 GC 在 `collect()` 末尾统一排空。**
> 契约：`markValue` 可重复调用、可在标记阶段内任意时刻调用；`collect()` 负责收敛。
> 在标记阶段之外调用 `markValue` 是**未定义行为**。

规格书 §5.3 推荐 A，我独立核对后**同意选 A**，但我的理由和规格书不同 ——
我发现 A 的实际成本**远低于**规格书的估计。

### 3.1 决定性证据：当前调用图里 A 不需要改 VM 一行代码

我核对了 `markValue` 的**全部 10 个调用点**：

| 位置 | 上下文 |
|---|---|
| `vm/VM.hpp:164, 165, 166, 171` | 全在 `setRootTracer` 回调体内（`VM.hpp:162-173`） |
| `vm/VMOptimized.hpp:481, 482` | 全在 `setRootTracer` 回调体内（`:479-491`） |
| `vm/VMOptimized.hpp:496, 497` | 在 `markTaskValues` 内，而它只被上面的 tracer 调用 |

**所有调用点都在 root tracer 回调里**，没有一处在别处。

再看收敛点。`GC::markAll()`（`vm/GC.hpp:246-260`）的结构是：

```
mark_stack.clear();
扫已注册 roots            (pushMarked)
扫已注册 root_ranges      (pushMarked)
if (root_tracer) root_tracer(*this);      // ← tracer 在这里逐个 markValue
drainMark();                              // ← 第 259 行，**本来就存在**
```

**`markAll` 的末尾已经有一个收敛点了。** 那么 `markValue` 内部
`drainMark()`（`GC.hpp:243`）在当前代码里就是冗余的。

更关键的是，`GC.hpp:238-242` 那段把它说成公开契约的注释，理由是：

> "外部（root_tracer 回调、VM.hpp）逐个调 markValue，**没人会在外面再调一次
> `drainMark()`**"

**这条理由被它自己的调用者 `markAll():259` 证伪了。** 外面就是有。

我还核对了反向风险：**没有任何调用点在 `markValue` 返回后立刻读 `marked` 位
做可达性判断**。全部是"把该标的都标一遍，然后统一收敛"的形态。

### 3.2 所以实际改动量是 3 处，其中 0 处在 VM

| # | 位置 | 改动 |
|---|---|---|
| 1 | `vm/GC.hpp:243` | 删掉 `drainMark();` 调用 |
| 2 | `vm/GC.hpp:238-242` | 改写契约注释（删掉"必须自己排空"的说法） |
| 3 | `vm/GC.hpp:256-257` | 改写注释 —— A 下 `markAll` 末尾的 `drainMark()` 从"通常是空循环"变成**唯一收敛点**，绝不可删、不可前移 |

`VMOptimized.hpp:479-498` 与 `VM.hpp:162-173` 的 tracer 循环**不需要动**。

规格书 §5.3 估计"需要改 `VMOptimized.hpp:479-498` 的 tracer 和 `markTaskValues`，
去掉对'立即排空'的依赖"—— 实测这个估计高估了，因为收敛点一直都在。
（本任务只交付接口声明，上述 3 条属于接线范围，未执行。）

### 3.3 为什么不选 B

B 要求新实现复刻"每次 `markValue` 都排空"这个反直觉契约。

**"入队但不排空"恰恰是分代 GC 的正常形态**（young gen 入队，由后续阶段或
下一轮收敛）。强制每个实现在 `markValue` 里排空，等于把分代 GC 最自然的实现
堵死，只留单代全堆标记一种选择。既然本轮立意是"GC 可换"，
就不能把最常见的替代形态排除在接口之外。

### 3.4 契约里额外写死的两条

- **在标记阶段之外调用 `markValue` 是未定义行为。** 没有 `collect()` 在跑，
  就没人收敛工作栈。这是 A 唯一的代价，必须在接口里明说，否则实现者会误用。
- **不得在 `markValue` 返回后读 `marked` 位判断可达性。** 那时传递闭包还没算完。

### 3.5 `markValue` 参数取 `Value&` 而非 `const Value&`

与现状签名 `vm/GC.hpp:32` 保持一致。理由是面向未来：规格书 §4.2 计划给
`Value::as_object` 低位加 `forwarded` 标记，**压缩(compact)型 GC 会在标记阶段
回写转发后的指针**。用 `const Value&` 会把这条路堵死。

---

## 4. 对 §5.1 / §5.2 草案的补强（我自己判断后加的）

草案整体可用，但有 4 处空洞，都在接口文档注释里写清了。

### 4.1 `bytesAllocated` 与现有 GC 语义不一致（**最容易产出错误实现的坑**）

草案没定义 `bytesAllocated` / `liveBytes` 的区别。我查了现状：

`vm/GC.hpp:272-274` 的 `sweep()` 在回收时同时执行：

```cpp
bytes_allocated       -= objSize;   // 成员
stats.bytes_allocated -= objSize;   // 统计：也被减了！
stats.bytes_freed     += objSize;
```

所以现有的 `bytes_allocated` **实际等于活字节数**，而
`stats.bytes_allocated` 被减成了一个**会下降的"累计量"** —— 名字与行为矛盾。

我据此在接口里定为：
- `liveBytes()` = 活字节数。堆上限校验与 GC 配速**只应依据它**
  （现状 `ensureCapacity:128`、`collect():286` 用的就是活字节数；
  若用累计数，阈值会单调发散，GC 永远追不上）。
- `bytesAllocated()` = 累计分配总量，单调不减。

**后果：现有 GarbageCollector 满足 `liveBytes()`，但不满足 `bytesAllocated()`。**
接线时必须二选一（接口注释里写了）：
- **(a) 推荐**：给 `GarbageCollector` 补真正的累计计数器 —— `allocateRaw:297-298`
  的 `+=` 保留，删掉 `sweep` 里的 `stats.bytes_allocated -=` 即可。
  副作用：`--gc-stats` 输出会变（`Interpreter.hpp:814`）。我实测确认
  **该输出没有被任何 `.expected` 钉住，且目前没有任何 `.eko` 触发 `printGCStats`**，
  所以改动安全，但要在同一次提交里说明。
- (b) 把 `bytesAllocated()` 定义成 `liveBytes()` 的别名 —— 接口退化成两个同义
  方法，没有意义。不推荐。

### 4.2 `alloc(0)` 与对齐

草案没说边界。已补：
- `alloc(0)` 必须返回**非空、可 free 的唯一指针**（因为"不返回 nullptr"是硬约束，
  返回 nullptr 会让 `free` 无从下手）。
- 返回指针必须至少按 `alignof(std::max_align_t)` 对齐，因为它会被强转成
  `ArrayObject` / `MapObject` / `ClosureObject` 等任意对象类型。
  若 M2 的 arena 无法保证，再补 `allocAligned(size, align)` 重载 ——
  **现在不加**，因为还没有第二个实现能证明该需求真实存在。

### 4.3 `Stats` 成员缺默认初始化

草案写的是裸 `size_t bytes_allocated, bytes_freed, objects_alive, gc_count;`。
现状 `vm/GC.hpp:24-27` 也是这样，靠构造函数 `:121-124` 逐个赋值才没出事 ——
新实现漏掉一个就读到不确定值。已补 `= 0`。字段名与现状逐字一致，便于机械迁移。

### 4.4 根注册的所有权约定

草案没说谁拥有被注册的 `Value`。已写明：GC **不接管也不释放**被指向的 `Value`；
调用方必须保证注册期间存储有效。补这条是因为寄存器窗口会被扩容搬运
（`runtime/Task.hpp` 的 `reg_window` 是 `std::vector`），变动位置必须先
`remove` 再 `add` —— 这正是 `addRootRange` 存在的理由。

### 4.5 刻意偏离草案的一处

`Stats` 放在 `IGC` 里（草案如此），尽管它一半是分配器字段。按 §3.3 的关注点
分离，`Stats` 似乎该下沉到 `IAllocator`。**我选择保持草案位置**，因为：
`objects_alive` / `gc_count` 对纯 arena 分配器无意义，而这个结构本质是
"GC 的运行报表"。若强行下沉，会让 arena 实现被迫提供无意义的零值字段。
这是可辩护的取舍，不是疏漏。

---

## 5. 编译验证

`test/m1_iface_probe.cpp`（临时，验证后已删）覆盖：

1. 两个头可同时 `#include` 并通过 `-Wall -Wextra` 零告警
2. `IAllocator` 可被实现，且**不覆写 `collectIfNeeded`** 也能编译
   （验证"arena 无 GC 只需实现 2 个纯虚方法"这个 §3.3 核心论点）
3. `IGC` 可继承 `IAllocator` 并被实现；`Stats` 默认为 0
4. `IGC*` / 具体实现指针可上转 `IAllocator*`（继承方向正确）
5. `liveBytes()` / `bytesAllocated()` 可分别调用
6. `OutOfMemoryError` 可在实现体内 `throw`

```
$ g++ -std=c++17 -fsyntax-only -Wall -Wextra -Iinterpreter test/m1_iface_probe.cpp
exit=0
```

依赖闭包验证（`test/m1_dep_probe.cpp`）：

```
$ g++ -std=c++17 -Iinterpreter test/m1_dep_probe.cpp -o build/m1probe/dep.exe && build/m1probe/dep.exe
IGC.hpp 编译通过，include 闭包内无 Object.hpp / vm/GC.hpp
exit=0
```

ODR 硬错误验证（`test/m1_odr_probe.cpp`）：见 §2.3，**故意失败**，用于证明
§2.3 的警告属实。

## 6. 回归

```
$ python test\run_all_expected.py
  ==== 73 cases: 73 passed / 0 failed (vm) ====
```

**73/73 保持。** 三个新头没有被任何现有文件引用，所以对运行时的影响是
结构性的零（不是"跑一下没坏"这种经验性结论）。

## 7. 编码检查

```
$ powershell -File tools\check-encoding.ps1 -Root ekolang
OK  no fatal encoding issues
```

三个新头**均不在 BOM 名单**里（用 Edit 工具写入，无 BOM）。
