# B4.2 维度 3b —— 逃逸判定(闭包 + channel)阶段 B 判据准备

> **性质:判据准备 + 实测。本批未建任何 `.eko`,未改任何 `.expected`,未改任何 `interpreter/**`。**
> **唯一产出:本文档。**
> **基线 exe:`build/baseline/ekoc.exe` sha256 `1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79`(跑前跑后各校验一次,一致)**
> 测量脚本与全部临时用例在 `%TEMP%\opencode\b42d3b\`,`finally` 清理,**不进仓库**。
> 未执行任何 git 写操作。

---

## §0 结论摘要

**方案 §2 把这 4 例全标成阶段 B 是对的(4 例都写不出有意义判据),
但「写不出」的原因有三种,只有一种跟 B2 有关 —— 另外两种是本语言今天就有的缺陷,
不修掉的话 B2 落地后这 4 例仍然写不出来。**

| 用例 | 方案标的阶段 | 实测结论 | 真正卡在哪 |
|---|---|---|---|
| `nogc_escape_closure_capture` | B | **写不出** | 闭包不是一等公民(编译期缺陷),与 B2 无关 |
| `nogc_escape_closure_nested` | B | **今天就能写,且今天是红的** | 不卡 B2;卡在它会立刻变成一条 failing test |
| `nogc_escape_goroutine_send` | B | **写不出** | 字节码缓存路径不启用调度器 ⇒ 带 `go` 的程序跑第二遍必挂 |
| `nogc_escape_chan_send` | B | **写不出** | `op_chan_recv` park 后永不恢复 ⇒ 接收端永远收不到,判据无法观测 |

**唯一今天可交付的格子是 `nogc_escape_closure_nested`**,而且它今天稳定地红
(5/5 次复现,两种内存后端输出一致),这正是它作为交付物的价值 —— §5 给了可直接用的判据。

⚠ **实测中发现 4 个与 B2 无关、但会直接毁掉这 4 个用例的语言/编译器缺陷,详见 §1.3 / §2.3 / §6.1。
其中 §1.3 的「内建名静默吞掉用户函数」我自己第一轮就踩了,整批结果作废重跑,特此记录。**

---

## §1 实测:闭包捕获当前是怎么实现的

### §1.1 捕获物存在哪、怎么被引用(纯读码)

捕获走**共享单元(cell)**,不是值的拷贝。

| 位置 | 内容 |
|---|---|
| `Object.hpp:507-510` | `struct Upvalue { Value value; }` —— 共享单元 |
| `Object.hpp:512-556` | `struct ClosureObject { FunctionObject* func; Upvalue** upvalues; uint8_t upvalue_count; }` |
| `VMOptimized.hpp:184-199` | `loadLocal` / `storeLocal` —— **局部槽读写的唯一入口**。若 `f.cells[slot]` 非空,读写改道走 cell |
| `VMOptimized.hpp:210-224` | `cellForSlot(slot)` —— **当场装箱**。初值取自 `call_stack[frame_pointer + slot]`,`new Upvalue(init)` |
| `VMOptimized.hpp:2651-2698` | `op_closure` —— 操作数是**外层帧的局部槽号**,`cells[i] = cellForSlot(slots[i])` |
| `Compiler.hpp:554-576` | 编译端发 `OP_CLOSURE dst fnIdx uvCount [slot...]` |
| `VMOptimized.hpp:1360` | 帧返回时 `call_stack.resize(f.frame_pointer)` ⇒ **槽位立刻被后续帧复用** |

**关键事实(对逃逸分析直接相关):**

1. **捕获的是 `Value` 的副本(一个指针),对象本身不复制。**
   闭包与外层帧指向同一个 `Upvalue` 单元,单元里装的是同一个对象的指针。
2. **cell 由 `new` 分配,从不释放,也既不进 GC 也不进 arena。**
   `FunctionObject::create` / `ClosureObject::create` / `new Upvalue` 三处都走裸 `new`,
   `ObjectFactory.hpp` 只给 String/Array/Map 做了带 GC 的 create 重载
   (`VMOptimized.hpp:2673-2679` 的注释自己承认这是泄漏)。
   ⇒ **今天不存在「捕获物被释放」这个失败模式**;它只泄漏,不悬垂。
3. **帧槽位返回即复用**(`:1360`)。这是阶段 B 真正要防的悬垂来源 ——
   一旦逃逸分析把某个局部对象判成栈分配,`call_stack.resize` 就是它的死刑判决。

### §1.2 实测:能写出来的形状

| 形状 | 实测结果 |
|---|---|
| 捕获 + 在创建者内调用 | ✅ `closure sees: 10 30` |
| 捕获 + 写回共享单元 | ✅ `n = 2`(两个闭包共享同一个 cell,实测 `counter()` 返回 2) |
| 捕获 + **返回后调用**(`g := mkGetter()` 然后 `g()`) | ❌ `错误 [9:1]: 未定义的函数 'g'` rc=1 |
| `f := func() { ... }` 匿名函数字面量 | ❌ `错误 [1:5]: 期望表达式（遇到 'func'）` rc=1 |
| 闭包当实参传(`apply(get)`) | ❌ `错误 [2:5]: 未定义的函数 'fn'` rc=1 |
| 嵌套函数**先声明后使用** | ✅ 必须如此;反序报 `变量 'inner' 未声明` |

**⇒ 闭包在 ekolang 里不是一等公民:不能存进变量、不能传参、不能返回后调用。**
它只能被创建者在自己的函数体内按名字直接调用。
方案表给 `nogc_escape_closure_capture` 写的「闭包返回后调用」**在本语言里不可表达**。

### §1.3 实测:两层以上 upvalue 链解析错误(静默,确定性)

`lookupInChain`(`Compiler.hpp:431-448`)跨 `scopeChain` 查找时**不区分函数边界**,
返回的是**祖辈帧的槽号**;而 `op_closure` 无条件拿这个槽号去
`cellForSlot(slot)` —— 那是**当前(父)帧**的槽。

反汇编证据(`--no-cache --disassemble`,只摘相关行):

```
fn lvl1 entry=407 arity=0 nlocals=2 upvalues=0
fn lvl2 entry=416 arity=0 nlocals=1 upvalues=0     <-- lvl2 自己并没有捕获 x
fn lvl3 entry=419 arity=0 nlocals=0 upvalues=1
  419: LOAD_UPVALUE 1 0
  429: CLOSURE 2 11 1 uv0=r0                        <-- 在 lvl2 内部,uv 取的是 r0
  434: STORE_LOCAL 2 0                              <-- lvl3 被存进 lvl2 的 slot 0
  440: CALL_CLOSURE 4 3 0
```

`lvl2` 的 `upvalues=0` 说明编译器**没有**让 `lvl2` 先捕获 `x` 再由 `lvl3` 去读父函数的 upvalue。
它直接给 `lvl3` 发了一个指向「`lvl2` 的 slot 0」的捕获。
`op_closure` 执行时 `cellForSlot(0)` 装箱的是 **`lvl2` 的 slot 0 在那一刻的残留值**
(此刻 `lvl3` 还没被 `STORE_LOCAL` 写进去),于是 `LOAD_UPVALUE` 读到垃圾。

**根因(读码确认):** `Compiler.hpp:137-140` 的 `UpvalueInfo` 有 `isLocal` 字段
(`true`=来自局部变量,`false`=来自另一层 upvalue),但全仓库**只有 2 个调用点**,
且都传 `true`:

```
L858:  uint8_t uvIdx = addUpvalue(static_cast<uint8_t>(uv.scopeDepth), uv.slot, true);
L2493: out = addUpvalue(static_cast<uint8_t>(uv.scopeDepth), uv.slot, true);
```

**`isLocal=false` 是死代码** —— 从来没有被传入过,所以没有 Lua/Python 式的
「从父函数的 upvalue 再取一层」这条链。

**实测现象(用「毒化父函数 slot 0」把错误变成确定性可断言的):**

| 程序 | 实测 stdout | 应为 |
|---|---|---|
| 一层(`lvl2` 直接读 `x`) | `lvl2 wants x = 42 \| poison = 999` | ✅ 正确 |
| 两层,`lvl2` 的 slot0 = `poison=999` | `lvl3 wants x = 999 \| poison = 999` | ❌ 读到父帧 slot0 |
| 两层,`lvl2` 的 slot0..2 = 111/222/333 | `lvl3 wants x = 111 \| p0 = 111 \| ...` | ❌ 读到父帧 slot0 |

- 5/5 次复现,输出逐字节相同。
- `--gc=none` 与 `--gc=mark-sweep` 输出**完全相同** ⇒ **纯编译器缺陷,与内存后端无关。**
- 不毒化时读到的是残留值,表现为 `<object>` 或 `nil` —— 这两个值**不稳定**,
  直接拿它们当判据会得到一个时红时绿的测试(见 §5 的处置)。

**⚠ 这就是 `nogc_escape_closure_nested` 今天能写的原因:它测的是"多层 upvalue 链上的
捕获解析",而这一格今天就有确定性的、错误的、可断言的实现。**

---

## §2 实测:goroutine 间传对象当前的行为

### §2.1 机制(读码)

| 位置 | 内容 |
|---|---|
| `VMOptimized.hpp:2019-2066` | `op_go` —— 只建一个 `EkoTask`,**共享程序镜像与全局表**,不复制对象 |
| `VMOptimized.hpp:2052-2058` | 实参从 `call_stack` 取出进 `std::vector<Value> goArgs` —— **按值拷贝 `Value`(指针),对象不复制** |
| `VMOptimized.hpp:2077-2106` | `op_chan_send` —— 值进 `ChannelObject` 缓冲;满了则 `cur->park()` |
| `VMOptimized.hpp:2108+` | `op_chan_recv` —— 无数据则 `cur->park()` |
| `VMOptimized.hpp:3015-3034` | `enableScheduler()` / `disableScheduler()` |

**⇒ 跨 goroutine 传对象时,被传的对象必须活得比发送方帧久 —— 这正是 §3.3 表格第 3 行
「必须逃逸 → arena」要处理的场景,机制上确认成立。**

### §2.2 实测:`go` 传局部数组 —— 冷缓存能跑

```
func worker(payload) { print("worker got:", payload[0], payload[4]) }
func spawner() { local := [1,2,3,4,5]  go worker(local) }
spawner()
print("main end")
```
实测 stdout(cold / `--no-cache`):
```
main end
worker got: 1 5
```
✅ 语义正确。**注意 `main end` 在 `worker` 之前** —— 主协程不等子协程,
所以这条用例的输出顺序本身不确定,判据必须避开顺序断言(或按 `// diff: unordered` 比对)。

### §2.3 实测:两个使这 4 例无法落地的缺陷

#### 缺陷 A:字节码缓存命中路径**不启用调度器** ⇒ 带 `go` 的程序跑第二遍必挂

`Interpreter.hpp:573-604` 是缓存命中路径:`initVM()` → `vm->run()` → **`return`(L602)**。
而 `enableScheduler()` 只在**非缓存**路径 `Interpreter.hpp:777-780`。

实测(同一文件连跑):

| 次序 | 实测输出 | rc |
|---|---|---|
| 第 1 次(冷缓存) | `main start` / `main end` / `worker got: 77` | 0 |
| 第 2 次(热缓存) | `main start` / `运行期错误: 协程调度器没有启用,go 语句无法启动新协程。…` | **0** |
| 第 3 次(热缓存) | 同上 | 0 |
| 第 4 次 `--no-cache` | `main start` / `main end` / `worker got: 77` | 0 |

**更糟:缓存键是源码文本的哈希,不是文件名。**
`BytecodeFile.hpp:143-145` `defaultCachePath()` = `.lgg_cache_<hashSource(source)>.bc`。
实测把同一段源码换个文件名 `p_go2.eko`,直接命中 `p_go.eko` 的缓存文件
(`.lgg_cache_99DF7E086A3BE9C6.bc`,733 字节,两次运行后仍是同一个文件)并失败。

**⇒ 任何带 `go` 的用例在门禁里跑第二遍就会变,而且 rc 仍然是 0(不是失败信号)。**
主程序在中途就死了(`main end` 不再打印),但退出码是 0。

#### 缺陷 B:`op_chan_recv` park 后**永不恢复** ⇒ 接收端永远收不到

实测逐步打点:

| 程序 | 实测 stdout | rc |
|---|---|---|
| 发送方在**协程**里,主协程 `<-ch` | `M1 main start` / `M2 chan made` / `M3 spawned` / `P1 producer entered` / `P2 producer sent` —— **`M4 received` 永不出现** | **0** |
| 发送方**内联**调用(无 `go`) | 全部打出,含 `M4 received 42` | 0 |
| 空 channel、无发送者 | 停在 `M1 about to recv...`,进程静默退出 | **0** |

`op_chan_send` 里有 `wakeChannelWaiter`,但实测主协程 park 后没有被唤醒,
进程以 rc=0 静默结束,无任何错误信息。

**⇒ `nogc_escape_chan_send` 想测的「对象跨 goroutine 到达且完好」今天根本无法观测 ——
接收端永不返回,你连"收到的是不是原对象"都没机会断言。**
这一格不是"B2 还没做",是"语言本身这条路径还没通"。

---

## §3 `CHANGE-DEFAULT-NOGC-AND-AOT.md` §3.3 判定条件逐条摘出

原文表格(§3.3「必须新加的编译期检查」),逐条 + 映射到本维度 4 例:

| # | 写法 | 为什么在无 GC 下是错的 | 处置 | 属于本维度哪一例 |
|---|---|---|---|---|
| 1 | 把局部对象存进返回的 map | 生命周期超过作用域 | **编译期报错** | 不在 3b(属 `nogc_escape_store_map`) |
| 2 | **闭包捕获局部变量且闭包逃逸** | 同上 | **逃逸分析判定后决定** | `nogc_escape_closure_capture`<br>`nogc_escape_closure_nested` |
| 3 | **goroutine 捕获创建者作用域的对象** | goroutine 活得比作用域久 | **必须逃逸 → arena** | `nogc_escape_goroutine_send` |
| 4 | `defer` 引用即将销毁的局部对象 | 同上 | **必须逃逸 → arena** | 不在 3b(属维度 2 `nogc_scope_defer_ref`) |

**`nogc_escape_chan_send` 不在这张表里。** 它的依据是 §4.2「逃逸分析只能处理编译期可判定的逃逸」
列出的 4 类静态不可判定情形之一 —— **「跨 goroutine 边界传递」**,该节明确:

> 这些全部进 arena、永不回收。

**⇒ 判据性质不同,必须分开写:**
- 第 2 行是**条件式**的 ——「闭包逃逸则捕获物逃逸」,需要 B2 先判出闭包逃不逃。
- 第 3 行是**无条件式**的 ——「必须逃逸」,不需要 B2 判,只需要 B2 **执行**。
- `chan_send` 落在 §4.2,也是无条件式(全部进 arena),依据是 §4.2 而不是 §3.3。

**§4.4 逃逸分析判定点(初稿)里与本维度相关的 3 行:**

| 判定 | 规则 | 对应用例 |
|---|---|---|
| 被闭包捕获 | 闭包逃逸则捕获物逃逸 | `closure_capture` / `closure_nested` |
| 传入 `func` 参数 | 参数逃逸则实参逃逸(**需要函数摘要**) | `closure_capture`(若走传参形状) |
| 循环体内分配,循环外不引用 | **不逃逸**(可复用同一块栈空间) | 4 例都不直接测,但 `closure_nested` 的毒化写法会顺带碰到 |

> §4.4 原文:「**「函数摘要」是最大的工作量来源**…**所以 B2 的第一批必须是摘要机制,不是判定规则。顺序不能反。**」

---

## §4 四个用例落地后应该断言什么

> 判据写成**可执行**的形式。凡是现在还观测不到的,明确标出「需要 B2 提供 X」。

### §4.1 `nogc_escape_closure_capture`

**前置(与 B2 无关,必须先有):** 闭包得先是一等公民 ——
`g := mkGetter(); g()` 今天报 `未定义的函数 'g'`(§1.2)。
**B2 落地也修不了这个**,它是编译器前端的事。

**落地后的判据(4 条):**

1. **正确性**:`g()` 读到的必须是 `[10, 20, 30]` 的首尾 —— `10` 与 `30`。
   在 `--gc=none`(arena)与默认 GC 两种模式下 stdout **逐字节相同**。
2. **放置**:捕获的数组必须落 **arena**,不是栈。
   判据 = 逃逸分析报告该分配点 `escapes() == true`(需要 oracle,见 §6.2)。
3. **静默损坏防线(本用例的真正价值)**:`mkGetter` 返回后,主流程做 N 次大分配
   把 frame 槽位和 arena 块都压一遍,再 `g()`。
   若逃逸判定漏判(判成栈),`g()` 读到的就是被踩过的内存 ⇒ stdout 与 golden 不符。
   **判据 = 加大分配压力后 stdout 仍逐字节相同。**
4. **反向对照(防止"一律判逃逸"这种假做法)**:另写一个**闭包不逃出创建者**的形状,
   其捕获物**允许**判成栈。判据 = 逃逸报告里这一格是 `NONE`,
   且 `--gc-stats` 的 `objects_alive` 明显小于逃逸版本(证明确实没进 arena / GC 堆)。
   **没有第 4 条,一个"全部判逃逸"的实现也能让第 1~3 条全绿 —— 那等于没做逃逸分析。**

**需要 B2 提供:** ①per-allocation-site 的 escapes 决策;②可查询的 oracle(§6.2);
③`Value` bit2 区分「GC 堆 vs 栈/arena」(`CHANGE…md` §4.3,实测余量 4 bit、需 3 bit)。

### §4.2 `nogc_escape_closure_nested`

**这一格今天就能写** —— 判据见 §5。

**B2 落地后追加的判据:**

1. **多层链上的逃逸传播**:`lvl1 → lvl2 → lvl3` 三层,`lvl3` 捕获 `lvl1` 的 `x`。
   判据 = 逃逸报告里 **`lvl1` 的那个分配点** `escapes() == true`
   —— 不是 `lvl2` 的、也不是 `lvl3` 的。**链上任意一层逃逸,根上的分配点就必须逃逸。**
2. **中间层不引入额外逃逸**:一个三层链但闭包全都不逃出创建者,
   判据 = 根上分配点是 `NONE`。
3. **正确性**:两模式 stdout 逐字节相同,且等于 §5 实测出的正确值。

**需要 B2 提供:** ①跨函数层的逃逸**并查集/传播**(不是逐层传递);
②oracle 报出的是**根分配点**而不是中间层。

### §4.3 `nogc_escape_goroutine_send`

**前置(与 B2 无关,必须先修 §2.3 缺陷 A):** 否则这条用例跑第二遍就挂,
而且 **rc 仍然是 0**,门禁抓不到。

**落地后的判据(4 条):**

1. **正确性**:`worker` 读到的必须是 `[1,2,3,4,5]` 的首尾 —— `1` 与 `5`。
   两模式 stdout 逐字节相同。**注意主协程不等子协程(实测 `main end` 先打印),
   判据必须避开顺序断言,或按 `// diff: unordered` 比对。**
2. **放置**:数组必须 arena(`§3.3` 第 3 行「必须逃逸 → arena」,无条件)。
   判据 = 逃逸报告该分配点 `escapes() == true`。
3. **压力(本用例的真正价值)**:`spawner` 返回后主流程做 N 次大分配,
   `worker` 的输出仍正确。
   机制依据:`op_go` 的实参是 `std::vector<Value>` 按值拷贝、**对象不复制**
   (`VMOptimized.hpp:2052-2058`)⇒ 漏判逃逸就必然是悬垂指针。
4. **可复现性**:同一用例连跑 3 次 stdout 相同 —— 这是对 §2.3 缺陷 A 的回归钉子,
   **即使 B2 落地也要保留这条**。

**需要 B2 提供:** ①`go` 实参 ⇒ 实参 escapes 的判定通道
(读码确认 `EscapeSummary.hpp` 的 RETAIN 表里 `OP_GO` 已登记
`{retainsOperand=true, "实参交给新 goroutine"}`,算法侧已就位,**只差接线**)。

### §4.4 `nogc_escape_chan_send`

**前置(与 B2 无关,必须先修 §2.3 缺陷 B):** 接收端今天永远收不到,
**判据根本无法观测**。这不是"B2 还没做"。

**落地后的判据(4 条):**

1. **正确性**:接收端读到的必须是 `[100, 200, 300]` 的首尾 —— `100` 与 `300`。
   两模式 stdout 逐字节相同。
2. **放置**:`§4.2` 明确 channel 是静态不可判定通道 ⇒ `ch <- local` 的 `local`
   **无条件** escapes。判据 = 逃逸报告里这一格必然 escapes,
   **且不存在任何 `NONE` 的可能** —— 这是它与 `closure_capture` 的本质区别。
3. **两种 channel 都要覆盖**:缓冲(`make(chan int, 2)`)与无缓冲。
   ⚠ 现状只有 `make(chan T, size)` 一种语法(`test_channels.eko` 头部注释记录:
   `make(chan int, 2)` 是唯一能跑的写法),**`size=0` 能否用需另测**,不要假设。
4. **压力**:发送方返回后主流程大分配,接收端读到的仍完整。
   机制依据:`op_chan_send` 把 `Value` 存进 `ChannelObject` 缓冲,对象不复制。

**需要 B2 提供:** ①channel 发送操作符的 RETAIN 判定
(读码确认 `OP_CHAN_SEND` 已登记 `{retainsOperand=true, "交给另一 goroutine"}`,
`builtinSummary("send")` 也是 `{retainsArg=true}`,算法侧已就位,**只差接线**)。

---

## §5 唯一今天就能写的格子:`nogc_escape_closure_nested`

**方案 §2 把 8 例逃逸判定全标成阶段 B、7 例「阶段 B 才可写」。**
实测下来 `closure_nested` 这一格**今天就能写出有意义的判据** —— 因为它同时覆盖
「多层 upvalue 链上的捕获解析」,而这一格今天就有**确定性的、错误的**实现(§1.3)。

### §5.1 可直接使用的判据(实测数据支撑)

**关键技巧:不要拿 `<object>` / `nil` 当判据** —— 那是不稳定的残留值。
改为**毒化父函数的 slot 0**,让错误读数变成一个**已知的确定值**,判据就稳定了。

```eko
// nogc_escape_closure_nested.eko
// 阶段 A(今天就能跑)。测:多层 upvalue 链上的捕获解析 —— 纯前端语义,与内存后端无关。
// 判据用「相对断言」:内层要读的是最外层的 x(=42),但它会读到中层 lvl2 的 slot 0。
// 不要断言 <object>/nil —— 那是未初始化的残留值,不稳定。
func lvl1() {
    x := 42
    func lvl2() {
        poison := 999
        func lvl3() {
            print("lvl3 x =", x, "| poison =", poison)
        }
        lvl3()
    }
    lvl2()
}
lvl1()
```

**实测(基线 exe,cold / `--no-cache`):**

| 模式 | 实测 stdout | rc |
|---|---|---|
| `--gc=none` | `lvl3 x = 999 \| poison = 999` | 0 |
| `--gc=mark-sweep` | `lvl3 x = 999 \| poison = 999` | 0 |
| 连跑 5 次 | 5/5 逐字节相同 | 0 |

**正确的 `.expected` 必须是:**
```
lvl3 x = 42 | poison = 999
```

**当前实现下这一格是红的(实测 `999` ≠ `42`),而且应该保持红。**
理由:它测的是"捕获解析对不对",现在就是不对。把它写绿等于把 bug 固化成基线 ——
那正是 `b04-test-rebuild-plan.md` §4.3 防线 1~4 要防的事。
**绝不要**把实测的 `999` 写进 `.expected`。

### §5.2 落地它需要的前置决定(必须先定,不能拖到写用例时)

1. **它是 known-red 还是先修再写?**
   两条路,必须选一条:
   - **(a) 先修 `Compiler.hpp` 的 upvalue 链**(给 `addUpvalue` 补 `isLocal=false` 的调用点,
     在 `Compiler.hpp:2493` 那条 `storeLocal` 路径上判定"这个变量在本函数里不是局部、
     而是从更外层函数来的",然后发 `OP_LOAD_UPVALUE <父函数的 upvalue 索引>`)。
     修完再写用例 ⇒ 一次落地就是绿的。**这是推荐路径** ——
     缺陷在 B2 之前就存在,和逃逸分析无关,而且它会**污染所有阶段 B 用例的 stdout**:
     只要用例里有两层嵌套,golden 就得写成错的。
   - **(b) 先按 known-red 登记**,不进 `run_all_expected.py` 的通过判定,
     留一个 bug 编号。**代价:多一道防线,且要改门禁。**

2. **它是 B4.2 的产物还是 B2 的产物?**
   实测该缺陷与内存后端无关(两种后端输出一致),是**纯编译器前端 bug**。
   建议**移交编译器线**,不要塞进 B04 —— B04 是测试体系,不是修编译器。

### §5.3 为什么方案说"阶段 B"也没错

方案 §2 末尾的理由是「现在写只能写出『断言一个还不存在的编译错误』」。
对 `closure_capture` / `goroutine_send` / `chan_send` 三格,这个理由**完全成立**(§0 表)。
但 `closure_nested` 不同 —— 它不需要断言任何"还不存在的编译错误",
它断言的是**今天就该正确、今天就是不正确**的运行时语义。
**所以这一格可以现在就写,只是它一落地就是红的。**

---

## §6 给 B2 的接口需求清单

### §6.1 先修这 3 个(与 B2 无关,但不修 B2 落地后用例仍然写不出来)

| # | 位置 | 现象(实测) | 为什么挡住本维度 |
|---|---|---|---|
| 1 | `Interpreter.hpp:600-602` | 缓存命中路径 `return`,跳过 `:777-780` 的 `enableScheduler()` ⇒ 带 `go` 的程序**第二遍必挂**,且 **rc=0** | 挡住 `goroutine_send` / `chan_send` 的可复现性 |
| 2 | `VMOptimized.hpp:2108+` `op_chan_recv` | `cur->park()` 后永不恢复,进程 rc=0 静默退出 | 挡住 `chan_send` 的**可观测性** |
| 3 | `Compiler.hpp:858` / `:2493` | `addUpvalue` 两个调用点都传 `isLocal=true`,`isLocal=false` 是死代码 | 挡住 `closure_nested` 的正确性 |

### §6.2 B2 必须提供(否则 4 例的"放置"判据都写不出来)

| # | 需求 | 依据 |
|---|---|---|
| 1 | **per-allocation-site 的 escapes 决策**,且能被测试查询 | §4.1 判据 2/4、§4.2 判据 1/2、§4.3 判据 2、§4.4 判据 2 全依赖它 |
| 2 | **一个模式 oracle**:让用例能证明「这个对象真进了 arena / 真没进 arena」 | 方案 §4.2 模式断言:`--gc-stats` 对小程序**无区分度**(实测 `collections:0`/`objects_alive:4` 两模式相同),只有分配量足够大才有区分度 |
| 3 | **根分配点粒度的逃逸报告**(多层 upvalue 链上报根,不是报中间层) | §4.2 判据 1 |
| 4 | `Value` bit2:区分「GC 堆 vs 栈/arena」 | `CHANGE…md` §4.3,实测余量 4 bit、需 3 bit |
| 5 | `go` / `chan send` 的**无条件** escapes 通道 | §3.3 第 3 行 + §4.2 第 4 类 |

**读码结论:B2 的算法侧其实已经有了,只差接线。**
`interpreter/compiler/EscapeSummary.hpp`(70 KB,B1 交付)实测:
- 头文件注释自述「**接入流水线是下一批的事**」;
- RETAIN 表里 `OP_GO` / `OP_CHAN_SEND` / `OP_CLOSURE` / `OP_DEFER_PUSH` / `OP_STORE_GLOBAL` **均已登记**;
- `builtinSummary("send")` = `{retainsArg=true, "值进 channel"}`;
- 核心不变式:`kindEscapes()` 里**只有 `NONE` 不算逃逸**,`UNKNOWN` 算逃逸(宁可多判不可漏判)。

**但它没有被任何文件 `#include`。** 实测全仓库搜 `EscapeSummary` 只命中它自己
(`:1349` 的一处 `warnings_.push_back` 和头文件护栏名)。
`Compiler.hpp` / `Interpreter.hpp` / `main.cpp` 的 include 列表里都没有它。
**⇒ B2 的工作量主要是"把它接进流水线 + 在分配点落地决策",不是"重新写算法"。**

### §6.3 写这 4 个用例时的硬性写法约束(实测踩过)

**⚠ 绝不能用内建名给用户函数命名。** 实测把用户函数命名为下列名字,
**声明和调用都静默失败:rc=0、一行输出都没有、无任何错误信息**:

```
send  recv  make  close  append  cap  delete  string  int
listen  dial  accept  port  tasks
```

实测对照:

| 名字 | 实测结果 |
|---|---|
| `get` / `set` | ✅ 正常(`USER get RAN`) |
| `len` / `has` | 编译期报错 `函数 'X' 已经声明过了,不能重复声明` |
| `print` / `read` | 编译期报错 `'func' 后面必须是函数名…'func' 是关键字` |
| `new` / `panic` / `recover` | 编译期另报(与本维度无关) |
| 上列 14 个 | **rc=0,零输出,静默** |

**我自己第一轮整批 16 个探针就是因为把函数命名成 `make` 而全部假失败**
(以为"嵌套函数不执行"、以为"print 多参数失效"),换成 `build`/`inner` 后立刻正常。
特此记录,因为这类假失败会直接把人引向错误的根因分析。

---

## §7 本批改动清单

**代码改动:0 个文件。**
**`.eko` 新建:0 个。**(**方案标阶段 B 的 3 例确实写不出;第 4 例见 §5,需先定 known-red / 先修 的决定,不由本批擅自落地**)
**`.expected` 改动:0 个。**
**新建:1 个文件** —— `doc/b04-d3b-stageB-criteria.md`(本文)。

- 测量脚本 + 全部临时用例在 `%TEMP%\opencode\b42d3b\`,`finally` 清理,**不进仓库**。
- 临时工作区复制了 `test/lib/` 作为邻居(硬约束 8)。
- `cwd` = `ekolang`(硬约束 9)。
- **未碰** `test/run_all_expected.py`、`tools/ci_check.py`、任何 `interpreter/**`、
  任何不是分配给我的 `.eko` / `.expected`。
- **未执行任何 git 写操作。**

**基线 exe 校验:** 跑前 `1992e8cc…` = 跑后 `1992e8cc…`,一致,本轮结论有效。
`PATH` 特意清空到 `C:\Windows\system32;C:\Windows` 跑完全部测量
(三个 MinGW 运行时 DLL 现已随基线 exe 放置),以证明结论不依赖旧进程的 PATH。

---

## §8 本批**没有**验证的(不写"预计可行")

| # | 未验证项 | 为什么验不了 |
|---|---|---|
| 1 | B2 落地后这 4 例的实际 stdout | B2 未落地(且算法未接线,§6.2) |
| 2 | 闭包成为一等公民后 `g()` 能否正确读到捕获物 | 编译器前端没有这个能力(§1.2) |
| 3 | 缺陷 A / B 修好后 `go` / `chan` 的真实语义 | 修好之后才有可观测的接收端(§2.3) |
| 4 | `make(chan T, 0)`(无缓冲)是否可用 | 现状只实测过 `make(chan T, size>0)` |
| 5 | `--gc-stats` 的 `objects_alive` 在逃逸 / 不逃逸两种分配下的差值 | 需要 B2 的 oracle,现在两种分配都进同一个后端,无区分度 |
| 6 | `isLocal=false` 补上后多层 upvalue 链是否**真的**正确 | 需要改 `Compiler.hpp`(B2 线 / 编译器线的地盘),本批只读码未改 |
