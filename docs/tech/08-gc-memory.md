# 08. GC 与内存管理

> 目标：让 LGG 拥有可预测、可调试的垃圾回收与内存上限机制，避免 OOM 导致进程崩溃、避免长运行泄漏。

---

## 1. 设计目标

- **正确性**：存活对象不被误回收，死亡对象最终被回收。
- **可观测**：运行时可查询已分配字节数、存活对象数、GC 次数（`GC::Stats`）。
- **可控 OOM**：内存不足时以受控错误结束，而不是让 `new` 抛 `std::bad_alloc` 崩溃（8.2）。
- **内存上限**：可配置堆上限，超过即受控失败（8.5）。
- **最小停顿**：当前为 stop-the-world 标记-清除，单线程，足够单机脚本场景。

---

## 2. 当前实现概览

### 2.1 对象模型（`interpreter/core/Object.hpp`）

```
Object (基类)
 ├─ type: ObjectType          // STRING / ARRAY / MAP / FUNCTION / CLOSURE
 ├─ next: Object*             // GC 侵入式链表指针
 ├─ marked / size
 ├─ StringObject  (char chars[0] 柔性数组，capacity/length)
 └─ ArrayObject   (Value elements[0] 柔性数组，capacity/count)
```

对象通过 `StringObject::create(len)` / `ArrayObject::create(cap)`（`new char[]` 柔性数组）或 GC 感知重载 `::create(..., GarbageCollector* gc)`（`gc.allocateRaw` + 定位构造）分配。
> ✅ **8.3 已闭环**：VM 运行期所有数组/字符串对象均经 GC 感知工厂分配并挂入 GC 链表（`interpreter/vm/GC.hpp` 中的 `StringObject::create` / `ArrayObject::create(gc)` 重载），`gc.collect()` 与 `max_heap` 现在对脚本分配的数组/字符串真实生效（见第 7 节）。

### 2.2 回收器（`interpreter/vm/GC.hpp`）

- 侵入式单链表 `objects_head` 串接所有受管对象。
- 标记-清除（mark-sweep）：
  - `markAll()`：遍历根集（裸根指针、`addRootRange` 连续区间、`setRootTracer` 回调）→ `markValue` → `markObject`（按 `type` 下降到 `elements`/`pairs`）。
  - `sweep()`：扫描链表，未标记者 `delete[]` 回收，已标记者清除 `marked`。
- 阈值触发：分配前若 `bytes_allocated + size > next_gc_threshold` 自动 `collect()`。

### 2.3 根集（roots）

| 来源 | 接入方式 | 状态 |
|------|----------|------|
| 寄存器 `registers[256]` | `gc.addRootRange(registers, 256)` | ✅ 已实现 |
| 全局表 `globals` | `gc.setRootTracer` 遍历 | ✅ 已实现 |
| 调用栈 `call_stack` | `gc.setRootTracer` 遍历 | ✅ 已实现 |
| 常量表 `constants` | `gc.setRootTracer` 遍历 | ✅ 已实现 |
| VM 产生的数组/字符串对象 | `::create(..., &gc)` 工厂重载挂入 GC 链表 | ✅ 已实现（8.3） |

---

## 3. 内存上限与受控 OOM（已实现 ✅）

### 3.1 接口

```cpp
class GarbageCollector {
    void setMaxHeap(size_t maxBytes);   // 0 = 不限制
    size_t getMaxHeap() const;
    void setGcOnOom(bool enable);       // 分配失败前先 collect()（默认 true）
};

struct OutOfMemoryError : std::runtime_error {   // 受控 OOM 异常
    size_t requested;
};
```

### 3.2 流程

```
allocate(size):
    ensureCapacity(size):
        if max_heap>0 && bytes + size > max_heap:
            if gc_on_oom: collect()            // 先尝试回收
            if 仍超限: throw OutOfMemoryError  // 受控失败，不崩溃
    执行分配
```

### 3.3 VM 透传与错误转译

- `VM` / `VMOptimized` 构造时注册根集，并在 `run()` 外层 `try/catch`：
  - 捕获 `OutOfMemoryError` / `std::bad_alloc` → 置 `error_message = "RE_RUNTIME: ..."` 并返回 `1`。
- `Interpreter::captureVMError()` 将 VM 错误写入 `last_result`，使上层以 `RE_RUNTIME` 形式返回，而非进程崩溃。
- `Interpreter::Config::max_heap` 透传到 VM（`initVM` 中 `setMaxHeap`）。

用法示例：

```cpp
Interpreter::Config cfg;
cfg.max_heap = 64 * 1024 * 1024;   // 64 MB 上限
Interpreter interp(cfg);
auto r = interp.run(source);
if (!r.success) std::cerr << r.error_message;  // 受控 OOM 时输出 RE_RUNTIME

> CLI 已支持 `--gc-stats`（程序结束打印 `GC::Stats`，见 `Interpreter::printGCStats`）与 `--max-heap <N>`（设 `Config::max_heap`）。
```

---

## 4. 可观测性

```cpp
const GC::Stats& s = vm->gc.getStats();
// s.bytes_allocated / s.bytes_freed / s.objects_alive / s.gc_count
vm->gc.getBytesAllocated();
vm->gc.setThreshold(bytes);   // 调整自动 GC 阈值
```

---

## 5. 实施计划（Roadmap）

| 项 | 描述 | 状态 |
|----|------|------|
| 8.1 | **GC 压力测试**：分配大量短/长生命周期对象，验证存活数、GC 次数、bytes 统计 | ✅ 已完成（`test/gc_stress.cpp`，3 用例全通过） |
| 8.2 | **受控 OOM**：分配失败先 `collect()` 再重试，仍失败返回清晰错误而非崩溃 | ✅ 已完成（`OutOfMemoryError` + VM 转译 `RE_RUNTIME`） |
| 8.3 | **对象生命周期集成**：VM 运行期对象（数组/字符串/闭包）经 GC 分配，受 `collect()` 管辖 | ✅ 已完成（`::create(..., &gc)` 工厂重载 + `registerObject`，VM/VMOptimized 调用点统一传 `&gc`） |
| 8.4 | **弱引用 / finalizer**：为 IO/文件句柄等资源提供确定性释放钩子 | ⏳ 可选，未排期 |
| 8.5 | **内存上限**：可配置 `max_heap`，超限受控失败 | ✅ 已完成（`setMaxHeap` + `Config::max_heap`） |

---

## 6. 压力测试（`test/gc_stress.cpp`）

覆盖三个场景，构建目标 `gc_stress`：

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target gc_stress
./build/bin/gc_stress
```

- **case1 存活性**：每轮创建 5000 个无根对象后 `collect()`，20 轮后仅保留 1 个根对象 → 验证标记-清除正确。
- **case2 受控 OOM**：设 256 KB 上限并持续保留对象 → 触发 `OutOfMemoryError`（非 `bad_alloc`）。
- **case3 回收后再分配**：触顶后清空根并 `collect()`，可继续分配 → 验证上限为“软上限”而非永久锁死。

预期输出：

```
[case1] 存活对象=1  累计分配=2400024  累计释放=1600000  GC次数=20
[case1] PASS
[case2] 受控 OOM 触发: OutOfMemory: requested 24 bytes but heap limit reached after GC
[case2] PASS
[case3] 回收后重新分配成功，存活=1
[case3] PASS
ALL GC STRESS TESTS PASSED
```

---

## 7. 8.3 实现记录与验证（VM 对象接入 GC）

> ✅ 本节描述的缺口已在 8.3 中闭环，保留记录以便追溯。

原缺口描述：VM 运行期 `ArrayObject::create()` / `StringObject::create()` 直接 `new char[]`，指针交给 `Value`，GC 只追踪 `gc.allocate<>()/allocateRaw()` 分配的对象，二者未打通，导致运行期对象不受 `collect()` 管辖、`max_heap` 无法约束。

### 实际落地方案

- 为 `::create()` 增加 `GarbageCollector*` 重载（见 `interpreter/vm/GC.hpp` 中 `StringObject::create` / `ArrayObject::create(gc)` 的 out-of-line 定义）：用 `gc.allocateRaw(total)` 替 `new char[]` 并定位构造，随后 `registerObject` 挂入 GC 链表。
- `Object.hpp` 仅前向声明 `GarbageCollector`，工厂重载的声明放在 `Object.hpp`、定义放在 `GC.hpp`，避免循环包含。
- `GC::sweep()` 仍用 `delete[]`，与 `allocateRaw` 配对，释放侧无需改动。
- `VM` / `VMOptimized` 的所有 `ArrayObject::create` / `StringObject::create` 运行期调用点（数组字面量 `OP_NEW_ARRAY`、字符串连接 `OP_CONCAT`、输入 `OP_INPUT`）统一传入 `&gc`；`addConstant` / `setGlobal` 对对象值调用 `registerObject`。
- 闭环后，`8.5 max_heap` 与 `8.2` 受控 OOM 现在真实约束并回收脚本分配的数组/字符串总量。

### 8.3 验证

- 单元测试 `test/gc_stress.cpp`（用例 4/5）直接驱动 VM 对象工厂 `ArrayObject::create(cap, &gc)`：
  - 用例 4：大量滚动分配数组、仅保留最后一个引用，`collect()` 后存活对象=1、内容完好（`elem[3]==3`）、当前堆用量回落到单对象大小 → 证明运行期数组经 GC 回收且不被误回收。
  - 用例 5：全部保留引用并设小 `max_heap`，分配触顶时抛出**受控** `OutOfMemoryError`（非 `std::bad_alloc` 崩溃）→ 证明 `max_heap` 真实约束 VM 对象。
- 端到端 `.eko` 压力脚本（`test/gc_churn.eko` / `gc_oom.eko`）已编写，但运行受以下**既有语言缺陷**阻塞（非 GC 问题，建议单独修复）：
  1. 词法器以 `//` 注释/空白开头时 `tokens.back()` 越界崩溃 —— **已修复**（`Lexer.hpp` 增加 `tokens.empty()` 守卫）。
  2. 语义分析器拒绝函数内 `var` 声明（如 `func_full.eko` 亦报 `Variable not declared`）。
  3. 默认 `VM.hpp` 的 `OP_LOOP` 语义与编译器生成（`VMOptimized` 的相对回退）不符，导致 `while` 循环死循环。
  4. `print` 对数组/字符串对象渲染为 `nil`/`0`。

> 注：`FunctionObject` / `ClosureObject` 当前仍以 `new` 分配且不在运行期频繁创建，暂未纳入 GC（模式已就绪，按需接入即可）。

---

## 8. 设计取舍

- **停止-世界标记清除**：实现简单、无并发复杂度，适合单机脚本；长数组遍历的停顿在阈值内可接受。
- **侵入式链表**：零额外元数据分配，回收 O(1)；代价是对象必须带 `next` 字段。
- **软上限（受控 OOM 而非硬杀）**：回收后仍超限才失败，允许“释放后继续”的自然恢复（case3 验证）。
- **异常式 OOM 而非错误码**：减少每层分配点的判空噪音；VM 顶层统一转译为 `RE_RUNTIME`。
