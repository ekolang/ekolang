# 17 — 方法与动态分派：把 `class` 从空壳变成真东西

> 日期：2026-09-30
> 起因：[16 步文档](16-state-pattern-and-map-key-defect.md) 写状态模式时得出一个结论 ——
> 「迁移表那一半能做，行为分派那一半只能退化成手写 `switch`」，根因是**没有方法**。
> 结论：方法这个缺口可以补，而且**不需要新语法**。
> 验证：`python test\run_all_expected.py` → **72 / 72**；`python test\native_diff.py` → **107 / 110**。

复现：`interpreter\ekoc_try.exe --no-cache test\test_state_machine.eko`

---

## 1. 设计决定：不加 Go 式 receiver 语法

第一反应是加 `func (r T) M()`。**否决了**，理由三条：

1. lexer / parser / AST / 两套后端全都要动，而 `class X { func M(self, a) {...} }`
   **两端早就解析得了** —— `self` 就是第一个形参，`class` 早就存在。
2. 本语言没有指针、没有 vtable、没有继承。Go 的 receiver 语法在这里只是**多一种写法**，
   不会带来它原本解决的那些问题。
3. 已有的 `class` 此前是个**空壳**（见 13 步文档 §4.0：两侧都是空壳且方向相反）。
   空壳已经存在了，与其再加一套语法，不如**把它填上**。

于是判定点只有一处，很小：

> 解析到 DOT 之后，如果紧跟 `(`，这就是一次方法调用 —— 不管接收者是谁。

这行判定两端早已存在（`x.M(args)` 本来就能解析）。我做的只是把
**「解析得出的调用」和「怎么执行」**这两件事对上。

---

## 2. 数据模型：实例就是普通 map

没有指针、没有 vtable，实例统一是普通 map：

```eko
tl := { "state": Red(), "log": [] }
// Red() 实际上就是 { "__type": <类名 Red> }
```

保留键 `__type` 记类名。**没有隐藏类、没有字段偏移、没有 GC 屏障**，一套 map 走天下。

### `__` 前缀键对用户不可见

`__type` 存在 map 里，`print` 会打印它、`len` 会算它、`range` 会遍历它 ——
这三处都得手动跳过。规则是「`__` 前缀键一律不可见」，
定义在 `Object.hpp::isHiddenKey` / `eko_runtime.h::eko_is_hidden_key`（两份，见 §5）。

```eko
x := Red()
print(x)        // {} 而不是 { __type: Red }
print(len(x))   // 0 —— 字段还一个都没填
for k in x { }  // 不迭代
print(x["__type"])   // ✅ 仍然可以直接读
```

`len` 的实现值得单说：map 维护 `hidden_count`，`len` 返回
`entry_count - hidden_count`。所以 `len` 是 O(1)，代价是**每次 set/remove 都要多判一次前缀**。

> **一个坑**：`MapObject::remove` 里判 `__` 必须发生在 `delete[] key` **之前**。
> 判晚了就是 use-after-free —— 内存里已经放回去的指针。这个顺序在代码里有注释钉着。

---

## 3. 两个新操作码

| 操作码 | 值 | 操作数 | 作用 |
|---|---|---|---|
| `OP_MAKE_TYPE` | `0x92` | **2**（dst, typeNameIdx） | 造一个实例（带 `__type` 的空 map） |
| `OP_METHOD_CALL` | `0x93` | **4**（dst, recvReg, nameIdx, argc） | 按接收者**运行期类型**分派 |

`OP_METHOD_CALL` 的栈布局是**接收者先 PUSH，再 PUSH 显式实参**：

```
[recv, a1, a2, ..., aN]
  └ 栈底        └ 栈顶
```

进函数时整体挪进 `locals[0..argc]`，于是 `self` 恰好是 `locals[0]` ——
**`self` 是语义上的第一个形参，不是特殊寄存器**。这个设计让「方法」和
「普通函数」在 VM 里几乎共用同一条路径：`enterFunction(fnIdx, argc, dst)`
这个 helper 被 `VMOptimized` 和 `VM` 各有一份，定义在 `#undef` 宏**之前**
（放在后面会被宏吃掉，这是本轮踩到的一个具体坑）。

### 方法表：`ClassName::method` → 函数下标

**编译期**建好，键是字符串 `类名::方法名`：

```cpp
methodIndex_[className + "::" + nameTok.text] = idx;
```

难点在于：**字节码缓存里没有方法表这一节**。`FunctionEntry` 只有下标，没有名字，
所以没法在反序列化时重建这张表。

**解法**：`BytecodeFile::deriveMethodTable` 在**缓存命中时**从函数名反推 ——
函数名恰好含**一个** `.`（`Red.Fire`）就是方法，转成 `Red::Fire`。

```cpp
size_t dot = n.find('.');
if (dot == npos || dot == 0 || dot+1 >= n.size()) continue;
if (n.find('.', dot+1) != npos) continue;   // 多个点，不是方法
```

于是**不新增任何缓存 section**，缓存文件格式不变。加一个 section 意味着
缓存版本号要动、旧的缓存文件要作废、两条后端都要同步 —— 为了一张能推出来的表
付这个代价不值得。

---

## 4. 一个刻意的兜底：`math.add` 式的模块命名空间

`x.m(...)` 查不到方法时，**不是报错，而是再试一件事**：

> 把 `x` 当作一个 map，「字段值是函数下标」，取 `x[m]` 那个函数来调。

这是本语言既有的模块命名空间约定（`math.add`），和模块成员变量走的是同一套。
`OP_METHOD_CALL` 的兜底分支做的就是这个。

摘接收者时有个细节：接收者在栈底那侧，要摘的是

```cpp
erase(begin + size - argc - 1)     // ✅ 栈底侧
// 而不是 pop_back()                 // ❌ 那是栈顶，最后一个实参
```

`argc` 个实参 + 1 个接收者 = 要跳过末尾 `argc + 1` 个元素中的第一个。
写错的话 `math.add(2, 3)` 会拿 `2` 当接收者、丢掉 `3`，而且**不报错**。

---

## 5. 两端一致性：哪些是「两份实现」

本仓库有两条后端（字节码 VM / native 直译 C++），**同一语义要写两遍**。
本次新增的、必须手抄两份的东西：

| 东西 | VM 侧 | native 侧 |
|---|---|---|
| `__` 前缀不可见 | `Object.hpp::isHiddenKey` | `eko_runtime.h::eko_is_hidden_key` |
| `len` 排除隐藏键 | `MapObject::visibleCount()` | `EkoMap::visibleCount` |
| `range` 跳过隐藏键 | 两处 range 循环 | `EkoMap::forEachInVMOrder` |
| 方法注册表 | `vm->setMethodTable()` | `eko_register_method` |
| 分派时的类型标签 | `dispatchTypeTag` | `eko_dispatch_tag` |
| 造实例 | `op_make_type` | `eko_make_type` |
| 方法调用 | `op_method_call` | `eko_method_call` |

> **`eko_is_hidden_key` 为什么不能 inline 进 `Object.hpp`**：
> `main.cpp` 同时 include 编译器与运行时头文件，那是**同一个 TU**。
> 同一个符号定义两次会报 redefinition（不是链接期重复定义，是编译期直接断）。
> 解决办法是让运行时逻辑收敛到 `eko_runtime.h` 的包装函数里 ——
> 这也是 §5 表里每一行都写成「VM 一份 / native 一份」的原因。

接线共四处（`Interpreter.hpp`）：三个是给 VM，`method_table` 的第四处要把
**模块方法的下标加上 `moduleFnBase`** —— 模块方法在缓存里排在主函数之后，
下标空间不连续，不加偏移就查错。

native 侧另加了三样：

1. 零参构造器 `EkoValue C()`；
2. `__eko_register_methods()`，在 `main()` 开头调用；
3. 生成的 `main()` 整体裹 try/catch，把运行期异常转成
   **「stderr 一行 + 退出码 0」** —— 与 VM 行为对齐（否则差分测试会因退出码不同而失败）。

---

## 6. 过程中修掉的 3 个真实缺陷

这三个都不是「方法功能的一部分」，是写方法时**被撞出来的既有缺陷**。

### 6.1 `ia["x"]` 静默读第 0 个元素 ★ 最阴

```eko
ia := [10, 20, 30]
print(ia["x"])   // 修复前：10 —— 不是 nil，不是报错
```

**根因**：`op_get_elem` 的下标转换用 `toInt`，而 `toInt` 对非数字给 `0`。
于是 `"x"` 被当成下标 `0`，返回第 0 个元素。

修法：`ARRAY` 与 `STRING` 两个分支里，**非数字下标返回 nil**（不再调 `toInt`）。
浮点下标仍然截断（`ia[1.9]` → `ia[1]`，这是有意保留的既有语义）。

> 为什么一直没被发现：`len(ia)` 返回数字，`has(ia, "x")` 走另一条 opcode。
> 只有**下标是变量、且变量的值恰好是字符串**时才会露出来 ——
> 而这类写法在真实代码里基本不出现。

### 6.2 `class` 构造器不支持前向引用

```eko
class Red  { func Fire(self, e) { return Green() } }   // Green 还没声明
class Green { }
```

**修复前**：编译错。**修复后**：正常。

**根因**：`prescanGlobals` 只给 `FUNC` 预登记函数槽位，不认 `CLASS`。
而 `registerTypeConstructor` 是**新 push** 一个槽位，所以后声明的 `Green`
拿到的下标和 `Red.Fire` 里引用的下标对不上。

修法：`prescanGlobals` 对 `class X` 也 `reserveFunctionSlot`，
`registerTypeConstructor` **回填那个占位槽**而不是新 push。

### 6.3 `OP_METHOD_CALL` 的操作数表写成 5

新操作码的操作数数目表漏了一处：写成 5（应为 4）。后果是**反汇编整体错位** ——
从这条指令往后的字节全被解释成操作数。

这类错误编译器不会报，因为表和发射端是各自独立的数字。**是 `--disassemble`
的输出对不上才发现的。** 加操作码时这张表和 `emit` 必须一起改。

---

## 7. 顺带修掉的 3 个语义分析缺陷（方法把它们暴露出来了）

这三条**都不是方法功能的一部分**，是语义分析器早就有的漏洞。
以前没暴露，是因为被扫成噪声的 token 里**没有标识符**。

方法名（`Loud`）是标识符，于是第一个露馅。

### 7.1 `print` 只分析第一个实参

```eko
print("a", "go".Loud())
// 修复前： 错误 [7:13]: Variable 'Loud' not declared
```

`analyzePrint` 分析完第一个实参就返回，返回位置落在逗号上；
语句循环从逗号继续，把 `"go" . Loud` 当成**一条条新语句**重扫，
`Loud` 于是被当成变量引用。

**报的是「`Loud` 没声明」，真因是第二个实参从来没被当成表达式看过。**
—— 这条错误诊断的误导性比缺陷本身更值得记。

修法：逐个实参按表达式分析，循环结构与 `Compiler::parsePrint` 对齐（含尾逗号）。

### 7.2 裸函数调用语句的实参也被重扫

```eko
f("a", "go".Loud())   // 同一条错误
```

语句层的 `IDENTIFIER` 分支只在 `ekoIsBuiltin(name)` 为真时才走调用语句路径，
**用户函数一律掉进 `analyzeAssignment`**。后者把 name 当**赋值目标**查了一遍
（这步有用，能报「函数没定义」），然后遇到 `(` 就 break，把实参留在原地。

修法：判据放宽到「名字后面紧跟 `(`」就当调用语句。赋值目标（`x = ...`）
和短声明（`x := ...`）第二个 token 都不是 `LPAREN`，**不会误伤**。
函数名本身仍然要查 —— 调了个不存在的函数是真实错误。

> **互递归以前能过也是侥幸**：`func isEven` 调 `isOdd` 时实参是 `n - 1`，
> 里���没有标识符，被重扫成噪声刚好无害。

### 7.3 方法调用作为独立语句

`recv.M(args)` 单独成行时，DOT 分支消费了 `.M` 但**不吃实参**，
于是又落进同一个坑。现在 DOT + 成员名之后若紧跟 `(` 就吃掉实参列表。

> 注意这**不影响** `obj.M = v`：那时下一个 token 是 `=` 不是 `(`。

三个入口现在共用一个 `skipCallArgs`，不再各写一份循环 ——
**两份拷贝意味着以后两处都得记得同步。**

---

## 8. 已知的能力边界（不是 bug，是「这样设计的」）

| 边界 | 表现 | 为什么这样 |
|---|---|---|
| 没有继承 | 方法只能调本类的方法 | 无 vtable、无 `extends`（11 步文档 P2） |
| 没有一等函数值 | 方法不能当值传来传去 | 11 步文档 P0，未做 |
| 方法重载 | 不支持，`add(a)` 和 `add(a,b)` 不能共存 | 无静态类型，判定不出该选哪个 |
| 查不到方法 | 兜底成模块命名空间查找（§4），**不是立即报错** | 与既有 `math.add` 约定一致 |
| 方法表下标 | `uint8_t`，> 255 个方法会被跳过 | 常量池同款限制（见 01 步文档） |

---

## 9. 验证

| 套件 | 本任务开始时 | 现在 |
|---|---|---|
| VM 权威 `run_all_expected.py` | 71 / 71 | **72 / 72** |
| native 差分 `native_diff.py` | 107 / 109 | **108 / 110** |

`test/test_state_machine.eko` 从 49 行输出扩到 **100 行**，
在 **VM 与 native 上逐行完全一致**（`Compare-Object -SyncWindow 0` 无差异）。

### 那 2 个差分失败

| 文件 | 定性 |
|---|---|
| `test_channels` | 既有缺口：native 不认识 `chan`（13 步文档 §18.4）|
| `test_chan_type` | 另一 session 14:12 新加的**未跟踪**测试，native 抛 `不支持的表达式类型` |

**两个都不是本次改动造成的**，依据是硬的：

- `NativeBackend.hpp` 本次 diff 为 **8 行新增 / 0 行删除**（其余已在
  14:07 的 WIP 快照里提交）—— 纯新增不可能删掉任何表达式处理；
- 两者在 `--filter` 单独复跑下**稳定复现**，不是差分抖动；
- `test_chan_type` 是 `git status` 里的 `??`（未跟踪），文件 mtime 14:12:29，
  不属于我这条线。

> ### ⚠️ 基线在我自己写这段话的时候漂了（值得单独记）
>
> 我第一遍跑出的是 **107 / 110、3 个失败**，第三个是 `test_struct_decl`。
> 写完这段之后复跑，它变成了 **PASS** ——
> 因为另一 session 在 14:22:40 把 `test_struct_decl.eko` **和它的 `.expected`**
> 一起重写了。
>
> **`test_struct_decl` 不是被「修好」的，是被「换掉」的**：
> `.eko` 和 `.expected` 同时改，通过与否已经不能说明原来那个缺口还在不在。
>
> 这正是 [13 步文档](13-syntax-coverage-and-defects.md) §20 记的那条纪律，
> 我这次是**亲身再撞一遍**：表格里的数字在写下的那一刻是真的，十分钟后就是假的。
> 所以上面那行「现在」的真实含义是「**15:0x 那一跑**」，
> 引用它的人必须连时间一起看。

---

## 10. 结论

补上方法之后，状态模式的降级**有两处被解除**（详见 16 步文档 §8）：

| 16 步文档记的降级代价 | 现在的状态 |
|---|---|
| 状态名拼错编译不报错，落到 `default` 被忽略 | **消除** —— 「状态」是类名，写错就是编译错误 |
| 加状态要改三个地方（表 + 数组 + switch） | **消除** —— 加一个类就行 |
| 行为分派是手写 `switch` | **消除** —— `fire(ctx, e)` 一个入口，按运行期类型分派 |
| 守卫条件进不了迁移表 | **仍然存在** —— 需要一等函数值（11 步文档 P0）|

`test_state_machine.eko` 第九部分用**同一个 `fire`** 驱动两个状态族
（红绿灯 4 态 + 订单 5 态），中途**现场加了一个 `Off` 状态而 `fire` 一行没改** ——
这是「加状态只改一个地方」的直接证据，不是靠注释声称的。

还剩一个反直觉的发现：`class string` 可以给内建类型挂方法，`"go".Loud()` 可用。
`string` 本身是内建的类型转换函数，内建名优先于用户函数，所以 `class string`
的构造器**永远不会被调用** —— 但方法分派按 `string::Loud` 查表，
**和函数名是不是内建无关**。

> 排查方法挂不上时，方向应该是**「类型标签对不对」**，不是「函数名被谁遮住了」。
> 这两件事看起来相关，其实正交。

---

## 11. 交叉引用

- [16 步文档](16-state-pattern-and-map-key-defect.md) — 状态模式的降级实现，以及它被本文解除的部分
- [13 步文档](13-syntax-coverage-and-defects.md) §4.0 — `class` 曾是空壳（本文把它填上）、§4.1–4.7 其余缺陷
- [11 步文档](11-design-patterns.md) §3.5.4 — P1「方法（receiver 语法）」**已完成**，本文是它的实现记录
- [06 步文档](06-vm-opcodes.md) — 操作码表（本文新增 `0x92` / `0x93`）