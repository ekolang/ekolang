# T8 — 直接编译（native AOT）路线的当前状态与后续排期

> 本文件是**实测记录**，不是设计愿望。所有数字都来自本文档写作当天在
> `C:\poject\litematica-preview\ekolang` 上跑出来的结果。
>
> 之所以要单独开一份：仓库里此前的若干「缺口清单」散落在对话和任务文档里，
> 已被后续实现推翻过两次（`import`、闭包都曾被记为 native 未实现，实际早已
> 落地）。**清单会腐烂，日期和判据不能省。**

## 一、路线定位

eko 有两条后端，共用同一份前端（lexer → parser → AST）：

| | VM 路径（默认） | native 路径（`--target=native`） |
|---|---|---|
| 中间表示 | 字节码（`Compiler.hpp` 直接编译 token 流） | C++ 文本（`NativeBackend.hpp` 遍历 AST） |
| 执行 | `VMOptimized` 解释执行 | g++ 编译成独立 exe |
| 协程 | `EkoTask` + `Scheduler`，协作式 | 同步执行 |
| GC | 有（`GC.hpp`） | 无，靠 `new` 不释放 |

**native 是主线**（用户明确要求「先确保直接编译路线而不是虚拟机」）。
VM 在文档与判据里的角色是**对照基准**，不是最终产物。

一条重要的路线优势，实测确认过：**native 的 `import` 不需要运行时**。
VM 侧的实现（`Interpreter.hpp:130 loadModule`）是「编译模块 → 起一个临时 VM
跑一遍 → 收割导出 → 注入全局命名空间」，还要深拷贝常量池以免临时 VM 的 GC
释放共享对象（`Interpreter.hpp:206-222`）。native 侧则是把模块源码解析进
**同一份 AST**，编进**同一个 C++ 文件**（`NativeBackend.hpp:278 loadImports`，
名字经 `math__add` / `math__PI` 前缀重定向）。没有临时 VM，没有跨运行时对象
边界，也就没有那类生命周期问题。

## 二、实测基线

命令（工作目录 `ekolang/`）：

```
python test\run_all_expected.py     # VM 权威套件
python test\native_diff.py          # 两后端逐字节差分
```

**VM 权威套件：41 cases / 41 passed / 0 failed**

**两后端差分：78 total / 72 通过 / 6 失败 / 0 跳过**（耗时 153s）

差分的判定口径（`test/native_diff.py`）：
- 跑 VM 与 native 各一次，比较 **stdout**，经 `normalize()` 归一化：
  去 CR、逐行 rstrip、去尾部空行（`native_diff.py:31`）
- 任一侧 rc ≠ 0 时，只要求 rc 相等 + 有一行输出不同就算失败（`:330`）
- `--filter` 走通配符，`--filter "math*"` **无效**，必须 `"*math*"`

> ⚠️ 差分结果会**抖动**。批量跑时 Windows 上残留的 `.native.exe` 文件锁会让
> g++ 链接失败，表现为 `exit code 不一致 VM=0 NAT=1` 或 `NAT=4294967295`
> （= -1）。这些用例单独连跑 3-4 次全过。判读失败清单时**必须**先单独复跑
> 确认，再当成真缺口。抖动名例：`probe_speed_arith`、
> `test_feature_for_var`、`test_feature_nested_for`。

## 三、剩余 6 个失败的分类

### 预期内，不需要修（2）

| 用例 | 现象 | 原因 |
|---|---|---|
| `gc_oom` | VM rc `0xC0000409`，native rc `0` | VM 有 OOM 保护会中止运行；native 无 GC，跑得完就退出。**行为差异源于设计，不是 bug** |
| `test_bad` | 两边都拒绝，但 rc 与消息格式不同 | 故意写坏语法的文件。native 走 AST parser，VM 走 token 流编译器，报错路径天然不同 |

这两个不必追求 rc 一致。若要消除 `test_bad` 的差异，只能靠对齐错误文案，
属于投入产出极低的事。

### 真缺口（4）

#### 1. socket 运行时缺失 —— `test_net` / `test_net_concurrent`

```
C++ 编译失败 (rc=1)：test_net.gen.cpp: In function 'EkoValue handle(...)'
```

`listen` / `dial` / `accept` / `recv` / `send` / `close` / `port` 在
`Builtins.hpp` 里注册为内建（`ekoIsBuiltin`），VM 侧有对应操作码
（`OP_SOCK_LISTEN` 等，`VMOptimized.hpp:628-637`），但 `eko_runtime.h`
没有对应实现。native 后端于是把它们当成普通用户函数调用，签名对不上。

**性质**：纯增量。不碰语义、不碰内存模型，只补函数。
VM 侧实现可参考 `interpreter/runtime/NetPoller.hpp`。
风险最低、覆盖 2 个用例，**应作为下一步首选**。

#### 2 & 3. defer / go 语义 —— `test_defer` / `test_goroutine`

```
test_defer     VM: "in main" 先出    NAT: "cleanup 1" 先出
test_goroutine VM: "main: launched 5 workers" 先出   NAT: "worker A done" 先出
```

同一个根因：两者都是**求值时机**问题，不是计算结果问题。

- **defer**：VM 在函数出口按作用域执行（LIFO），native 目前就地执行
  （`NativeBackend.hpp:1302`：`defer` 直接发成 `emitExprVal(*d->call)`）。
  修法是引入 `eko::ScopeGuard` 式的退出钩子，在生成的 C++ 函数体末尾挂上。
- **go**：VM 是协作式调度（`EkoTask` / `Scheduler`，`yield` 让出 OS 线程），
  native 同步执行（`NativeBackend.hpp:1295`）。结果一致但**输出顺序**不同。

两者都有**降级方案**（defer 就地执行 + 文档化；go 同步执行 + 文档化顺序差异），
但降级意味着放弃与 VM 的等价性。用户既然以 native 为主线，**降级是可以接受的**，
前提是明确写进语言文档，而不是让两个后端行为悄悄不同。

### 计划中但尚未动手（0 个失败用例，纯收益）

#### libm 数学内建

现状：`abs/min/max/clamp/sign/floor/ceil/trunc/round` 由
`interpreter/core/Prelude.hpp` 以**源码前置**方式提供（不是操作码）。
已实测两后端逐行一致。

问题：这 9 个函数走 eko 函数调用，实测 **eko 函数调用开销 7.2 ns**，
而计算本身只要 1-10 ns。prelude 形式对这批函数的开销是**计算本身的 5-7 倍**。
`pow` 实测 32.15 ns，其中绝大部分是调用开销而非乘方本身。

已设计的方案（用户已批准方向，待执行）：
1. `eko_runtime.h` 加 `inline` 包装（`eko_sqrt` / `eko_pow` / …），native 侧
   g++ 直接发 `sqrtsd`，负数才 tail-jump 到 libm
2. VM 侧加**一个** `OP_LIBM`（带函数 id 操作数），不是每函数一个操作码
3. **`Builtins.hpp` 里目前没有任何数学内建**，词法器 `kindForWord` 不撞名，
   可以安全加入
4. **必须同时删掉 prelude 的 `floor`/`ceil`/`trunc`/`round`**
   —— native 的 `std::floor(-0.0)` / `floor(NaN)` 与 prelude 走 `int(x)` 的
   语义会漂移。两后端必须逐位一致，只能有一份定义。
   `abs`/`min`/`max`/`clamp`/`sign` 留在 prelude。

实测的各函数 native ns（`-O2`，未加 `-fno-math-errno`）：

```
fabs 1.03   sqrt 1.49   trunc 1.52   floor 1.78   ceil 2.13
exp 6.96    log 6.95    fmod 7.20     hypot 7.51
sin 8.82    cos 10.61   round 13.25   pow 32.15
```

汇编形态：`sqrt` → 裸 `sqrtsd`；`fabs`/`floor`/`ceil`/`trunc` → gcc 内联位
操作（软件模拟，无专用硬件）；`fmod` → x87 `fprem` 循环，难例 `call fmod`；
`sin`/`cos`/`exp`/`log`/`pow`/`round`/`hypot` → 纯 `jmp libm`。

> 顺带澄清一个常见误解：「字节码原生」这个说法不成立。native 后端生成 C++
> 文本，g++ 自己发 `sqrtsd`；VM 跑在同一颗 CPU 上，字节码调 `std::sqrt`
> 落到同一条指令。不存在谁更快的问题，两条路殊途同归。

## 四、本轮已完成的修复

### parser：尾随逗号 + 无括号多实参（四处同病，合并成一个 helper）

`parser.hpp` 新增 `commaSeparated(closer, parseOne)`，替换原先散在
**列表字面量**、**map 字面量**、**调用实参**、**`print(...)` 实参** 四处的
`do { ... } while (match(COMMA))`。

结构必须是「**先吃逗号、再查收尾**」：

```cpp
do {
    parseOne();
    if (!match(COMMA)) break;   // 没有逗号 → 列表到此结束
    if (check(closer)) break;    // 尾随逗号 → 等价于没有
} while (true);
```

顺序反了会漏掉 `[3,]` 这种「逗号就是最后一个 token」的写法 —— 写成 do-while
循环条件时，那次条件为假、再也进不去，尾部那个 `,` 没人处理。
集中成一处后新增语法糖不会重蹈覆辙。

同时补上 `print 1, 2` 的无括号多实参（靠逗号判断边界，同时盯着 `;`/EOF，
否则 `print 1; print 2` 的第二条语句会把分号当逗号继续吃）。

**为什么重要**：尾随逗号在 VM 侧一直合法，native 之前直接报语法错误 ——
同一个源文件两个后端给出不同结果，比「都不支持」难查得多。

### map 输出顺序：一个被 `unordered_map` 掩盖的真分歧

修完尾随逗号后发现 native 把 map 打成 `<object>`，VM 打成 `{a: 1, b: 2}`。
查下去发现两层问题：

**第一层**：VM 侧自己有**两份** `printValue` 且行为不同 ——
`VMOptimized.hpp:181` 打印 map，`VM.hpp:248` 打成 `<object>`。
按实际生效的 Optimized 版对齐。

**第二层**（更严重）：native 用 `std::unordered_map`，迭代顺序由 libstdc++
的具体实现、桶数、哈希值共同决定，与 VM 的哈希毫无关系。实测：

```
VM     {"alpha":1,"beta":2,"gamma":3,"delta":4} → {beta: 2, gamma: 3, delta: 4, alpha: 1}
native 同上                                      → {gamma: 3, beta: 2, delta: 4, alpha: 1}
```

VM 那个输出**既不是插入序也不是字典序，是哈希序**（`Object.hpp:184`：
`hash = hash*31 + c`，桶数固定 16，头插法链地址）。

修法：`EkoMap` 换成复刻 VM 的实现 —— 16 桶 + `hash*31` + **头插法**。
头插这点是 18 键跨 16 桶必然冲突时反推出来的（`b.insert(b.begin(), ...)` 而
非 `push_back`），尾插会差一位。

新增 `test_map_order.eko`（34 行）覆盖：打印、range、覆盖写、新增键、
桶冲突、成员访问、缺键返回 nil。18 个键专门用来暴露桶冲突下的顺序。

### 三个顺带挖出的 bug

1. **`switch` 生成的是 `if (eko_eq(...))`** —— `eko_eq` 返回 `EkoValue`，
   不是 C++ `bool`，编译报 `could not convert ... from 'EkoValue' to 'bool'`。
   修法：包一层 `eko_truthy`。对 `==` 这类 bool 结果 `eko_truthy` 恒等，
   但对 `== nil` 这类混合比较它才是 VM 的一致语义。

2. **两个平级 `for i := 0` 生成重复声明** —— `for i := ...` 的 `i` 会被降级成
   具名 C++ 局部变量（`demoteGlobals`），VM 侧它只占一个寄存器。两个平级 for
   都写 `i := 0` 时，生成的 C++ 是同一作用域里两个 `long long i` →
   `redeclaration`。eko 里 `for i :=` 的 `i` 作用域仅限本循环，所以修法是给
   for 整条包一层 C++ 块作用域。

3. **`for k, v := range map` 逐项拿到 nil** —— 原本展开成下标循环走
   `eko_index`，但 map 元素在 `EkoMap` 里不是连续数组。改走
   `forEachInVMOrder`，与 VM 的桶遍历顺序一致。
   代价是需要知道「哪些变量初始化为 map」，由 `collectMapVars()` 预扫一遍
   AST 收集（只在能确定时走特殊路径，判断不了就退回下标循环，宁可功能弱，
   也不要在判断不了时生成错代码）。

## 五、已知但本轮不动的语义分歧

### 闭包写捕获：VM 与 native 语义相反

`test_closure` / `test_lang_fixes` 都 PASS，但它们只覆盖「读捕获」和
「非逃逸闭包」。压了一组 9 个用例后发现写捕获两边完全相反：

| 用例 | VM | native |
|---|---|---|
| 闭包内累加外层变量 | 0 | 20 |
| 闭包内写后读 | 0 / 0 | 0 / 42 |
| 闭包内直接赋值 | 5 | 99 |
| 外层改、闭包内读 | **1** | **2** |

最后一行是决定性证据：VM 里闭包读到的是**定义那一刻的快照**，不是活引用。

**根因**（VM 侧）：upvalue 机制设计齐全 ——
`OP_CLOSURE` / `OP_LOAD_UPVALUE` / `OP_STORE_UPVALUE` / `OP_CALL_CLOSURE`
四个操作码、`GC.hpp:187` 的 CLOSURE 标记分支、`Compiler.hpp:241` 的
`addUpvalue` 全都在。但 `Compiler.hpp:331-333` 初始化 upvalue 槽时发的是
`OP_LOAD_LOCAL`（把局部变量的**值**复制进寄存器），而不是 `OP_LOAD_UPVALUE`
（建立**引用**）。于是 `VMOptimized.hpp:2018` 的
`upvalues[i] = registers[srcReg]` 拷进去的就是一份快照。

顺带有个**悬垂指针**：`op_closure:2024` 执行 `delete[] upvalues`，而
`ClosureObject::upvalues` 存的正是这份数组的指针。

**为什么没直接修**：要做真 upvalue 需要 7 件事，只做前 3 件
（改 cell 存储、写捕获语义、去掉 `delete[]`）在当前语言里**测不出来**，
因为逃逸闭包根本无法表达：

```
var f = mk()      // mk 返回一个闭包
print(f())        // 错误 [8:25]: unexpected token ')' at statement level
```

`f()` 是**语法错误**。`parseClosureCall`（`Compiler.hpp:980`）存在且工作
正常，但唯一入口是 `Compiler.hpp:557-566` —— 仅当被调用者是经
`lookupInChain` 解析出的**捕获变量名**时才走。普通局部/全局变量持有的闭包
没有任何路径能到它。

完整修复还需要：4. 一等函数值类型（让闭包能当值传递）、5. 调用点分派
（`f()` 遇函数值走 `OP_CALL_CLOSURE`）、6. GC 把 cell 当根标记 + 协程收尾、
7. 帧回收后的 cell 存活策略（`enterFrame` 会 memset 整个窗口，槽位会被
下一帧复用）。

这是一次 VM 内存模型 + 类型系统的改造，不是补缺口。**需要单独立项。**

**native 侧现状**：`NativeBackend.hpp:636-770` 用 `[&]` lambda 实现闭包，
语义正确（活引用，词法作用域），但**逃逸被主动挡掉**并报错：

```
闭包 'get' 逃出了定义它的函数（被 return / 传给别的函数 / 存进变量）。
native 后端用 lambda 的按引用捕获实现闭包，逃逸出去就是悬垂引用；
请把它提到顶层，或改成用返回值把数据带出来。
```

这个限制是**诚实且安全**的（宁可编译期报错，不生成悬垂引用）。
由于 native 是主线，让 native 暂时领先于 VM 是可接受的，
但**不能让它悄悄发生** —— 需要在语言文档里写明。

### `go` / `defer` 与 VM 不等价

见上文第三节第 2、3 条。

## 六、推荐执行顺序

按「投入产出 × 风险」排：

1. **socket 运行时**（2 用例，纯增量，零语义风险）—— 首选
2. **defer 语义**（1 用例，需 `ScopeGuard` 式退出钩子）
3. **`go` 语义决策**（1 用例，需在「引入调度器」与「降级 + 文档化」之间选）
4. **libm 内建**（0 用例，但能砍掉 5-7 倍的调用开销）——
   注意必须同时删掉 prelude 的 `floor`/`ceil`/`trunc`/`round`
5. **VM 闭包真 upvalue**（单独立项，见第五节，范围最大）
6. **一等函数值**（VM 侧，让逃逸闭包可用）

## 七、每次改完必跑

```
# 1. 构建（注意：先构建到临时名再替换，避开文件锁）
g++ -std=c++17 -O2 -Iinterpreter -DEKO_VERSION_MAJOR=0 -DEKO_VERSION_MINOR=1 \
    -DEKO_VERSION_PATCH=0 -o interpreter\ekoc_new.exe \
    interpreter\main.cpp interpreter\console\console.cpp -lws2_32
# 确认 exit=0 后再替换 ekoc.exe

# 2. VM 权威套件（须全绿，当前 41/41）
python test\run_all_expected.py

# 3. 两后端差分（当前基线 72/78）
python test\native_diff.py

# 4. 有失败时，单独复跑确认不是文件锁抖动
python test\native_diff.py --filter "*具体名字*"
```

### PowerShell 陷阱（全部踩过）

- `Select-Object -First N` 会**截断构建管道并中途杀掉 g++**，产生静默坏
  二进制。→ 重定向到日志文件再 grep
- `Set-Content` / `Out-File -Encoding UTF8` 会加 **BOM**，导致词法错误。
  → `.eko` / `.expected` 一律用编辑器工具写，不走 PowerShell
- PowerShell 5.1 的 `>` 会把输出转成 **UTF-16LE**。要测字节级一致必须
  用 `cmd /c "... > file 2>&1"` 让 cmd 自己重定向
- `cmd /c "... > nul"` 会把输出管打死（报 `com1/lpt1` OpenError），产生
  **假数字**。→ 用 `| Out-Null`
- 捕获 stderr 用 `cmd /c "... > tmp 2>&1"` 再读临时文件
- 内联 `python -c "...{...}..."` 会被 PowerShell 解析器吃掉花括号。
  → 固化成 `.py` 文件（见 `test/show_gen.py`）

### 差分工具

`test/show_gen.py` —— 截取 `.gen.cpp` 里某个函数定义，用于诊断代码生成：

```
python test\show_gen.py test\xxx.gen.cpp "EkoValue mut("
```

找不到时它会列出文件里所有出现过的定义名，方便排查是不是函数被改名了
（如用户 `func main` 会被改名成 `eko_main`，避免与 C++ 入口撞名）。

## 八、并行开发注意

本仓库有**另一个进程同时在改**。本轮实测中它新增了：
`import` 的 native 实现（`loadImports`）、闭包的 lambda 实现、
`test_trailing_comma.eko` / `test_print_multi.eko` / `test_map_order.eko`
等测试，以及扩充测试集（`run_all_expected` 从 37 涨到 41 例）。

后果与对策：
- 我曾把已被实现的功能记为「缺口」，基于过期记录下了两次错误结论。
  → **任何「某功能未实现」的说法都先跑一遍验证**
- 多个 `native_diff` 实例并发抢同一批 `.native.exe` 会造成**文件锁假失败**
  → 跑差分前确认无并发实例
- 不要误杀无关的常驻进程（如 `python -m http.server`）

## 九、相关文件速查

| 关注点 | 文件 |
|---|---|
| 前端 parser（尾随逗号 helper） | `interpreter/parser/parser.hpp` |
| 数学库 prelude | `interpreter/core/Prelude.hpp` |
| 内建名清单（**单一来源**） | `interpreter/core/Builtins.hpp` |
| prelude 注入点 | `interpreter/main.cpp:163`（VM/native/dump 全覆盖） |
| REPL 逐行注入 | `interpreter/Interpreter.hpp:814` |
| native 代码生成 | `interpreter/backends/NativeBackend.hpp` |
| native 运行时 | `interpreter/backends/eko_runtime.h` |
| VM import 实现（临时 VM 收割法） | `interpreter/Interpreter.hpp:130` |
| VM 字节码编译器 | `interpreter/compiler/Compiler.hpp` |
| VM 解释器 | `interpreter/vm/VMOptimized.hpp` |
| 协程上下文 | `interpreter/runtime/Task.hpp` |
| 新操作码（追加在 `OP_COUNT` 前） | `interpreter/core/Opcode.hpp` |
| 字节码缓存 | `interpreter/bytecode/BytecodeFile.hpp`（`VERSION = 3`） |
| VM 权威测试 | `test/run_all_expected.py` |
| 两后端差分 | `test/native_diff.py` |
| 生成的 C++ 诊断 | `test/show_gen.py` |
