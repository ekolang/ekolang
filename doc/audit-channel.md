# channel 类型实现完整度审计

审计对象：`8dd758b` 引入的 chan 类型支持（`SemanticAnalyzer.hpp`、`Object.hpp`、`test_chan_type.eko`）
审计人：未参与 chan 实现的独立审计会话
日期：2026-09-30
审计树状态：`HEAD = 8dd758b`，工作区另有 3 个 docs 文件被其他 session 修改（与本审计无关）
构建：自建 `build/agent-chanaudit/ekoc.exe`，未触碰共享 `interpreter/ekoc.exe`

---

## 0. 一句话结论

**chan 处于「单协程内、简单收发场景能跑通」的状态。** 10 个受审维度里只有 3 个真正成立
（缓冲 FIFO、函数间传递、select 的报错），其余要么只做了一半，要么是**静默给出错误答案**。

发现 **5 个 P0**，其中 P0-1 是**可复现的内存越界访问（进程崩溃）**。

VM 与 native 在 channel 上**完全分叉**：native 侧 channel 支持为零。

---

## 1. 方法与可信度声明（先读这一节）

### 1.1 关于 `test_chan_type.expected` 的来源 —— 必须明确指出

**这个 golden 是抓取生成的，而且是我自己生成的。**

在本次审计之前的一个工作轮次里，我用 `cmd` 重定向把程序的 stdout 按字节复制成
`test/test_chan_type.expected`（317 字节，无 BOM，无 NUL）。它的产生方式是
「跑一遍，把输出存下来」，**不是**「按语言定义人工判定正确输出」。

所以：**`test_chan_type.eko` 通过这件事不携带任何正确性信息。** 它只证明
「当前实现对自己产生的输出是自洽的」。

本审计的结论正好是这句话的证伪性证据：golden 稳定通过的同时，存在 5 个 P0，
包括一个能稳定复现的进程崩溃。

### 1.2 我的探针怎么保证独立

`test/agent-chanmin/P01..P34`（34 个文件）。每个文件顶部都写死了
**独立判定依据**（Go / 语言定义语义），**在运行之前**写定。运行器
`build/agent-chanaudit/run_probes.py` 只做三件事：跑、记录、把「实际输出」与
「事先写定的要求」机械比对，判定 `HELD` / `VIOLATED`。

**运行器从不把观测输出写成 golden。** 观测值只落在
`build/agent-chanaudit/probe_results*.txt`，与 `test/` 完全分离。

### 1.3 我自己犯的一个判定错误（已修正，记录在案）

第一轮运行器的 `require` 判定只检查了「退出码是否为 0」，**没有检查 marker 是否真的出现**。
这造成 2 个假 HELD：P15（多生产者）和 P20（内建 send/recv）—— 它们退出码是 0，
但 stdout 是空的 / 是错的。

修正方式：用 `build/agent-chanaudit/rejudge.py` 从**已记录的 stdout** 重新判定，
不重跑程序。修正后 P15/P20 变成 VIOLATED。

这条记在这里是因为：如果我不复核自己的判定器，我会把两个静默失败当成「通过」报上去。

### 1.4 一个必须作废的中间结论

P17 / P18 / P22 三个 GC 探针**结论无效**，我主动作废它们。

原因：`VMOptimized.hpp:482` 是 `for (Value& v : constants) gc.markValue(v);`
—— **常量池被注册成 GC 根**。所以字符串**字面量**永远活着。
P17/P18/P22 送的哨兵都是字面量，它们靠「是字面量」侥幸存活，
根本没有测到「channel 缓冲区是否被追踪」。

P23/P24 用运行期构造的对象重做，仍然「通过」—— 但那是**假阴性**：
单个被 `delete[]` 的小块内存常常还能读出原样。
真正的证据是 P30/P31（见 3.1）。

---

## 2. 维度状态表

图例：**实现状态** = 语义是否真正成立；**测试覆盖** = 现有 72 个 golden 里有没有测到；
**VM-native** = 两侧是否一致。

| # | 维度 | 实现状态 | 证据（文件:行） | 现有测试覆盖 | VM-native 一致性 |
|---|------|---------|----------------|------------|----------------|
| 1 | **类型标注 `chan int` vs `chan str`** | **只有语法，没有语义** | `Object.hpp:381-455` `ChannelObject` **无任何元素类型字段**；`Builtins.hpp:73-79` 是名字表 | `test_chan_type` 覆盖了「18 个名字都能写」，**没有一个用例验证类型被强制** | **不一致**（native 连语法都没有） |
| 2 | **双向 / 单向** | 只有双向。无单向类型 | `Object.hpp:381` 单一 `ChannelObject`，无方向字段；`parser` 无 `<-chan` / `chan<-` 语法 | **零覆盖**。P04 显示 `var ro <-chan int = ch` 在 VM 上 **exit 0 静默通过** | **不一致** |
| 3 | **缓冲** | 容量 > 0 正确；溢出与 cap=0 错误 | `Object.hpp:403`；`VMOptimized.hpp:1891-1899` | FIFO 有覆盖（`test_channels` 第 2 节）。**溢出无覆盖** | **不一致** |
| 4 | **阻塞语义** | **大部分不成立** | `Object.hpp:403`（cap=0 不检查）；`Compiler.hpp:1540-1546` vs `parsePrint:1554` | **零覆盖** | **不一致** |
| 5 | **close** | **完全未实现** | `close` 编译成 `OP_SOCK_CLOSE`（`Compiler.hpp:1217-1225`）；`Hook.hpp:50-55` `asSocket` 拒 channel；`Syscall.hpp:154-155` `sockClose(nullptr)` 直接 return。`OP_CHAN_CLOSE`（`Opcode.hpp:114`、`VMOptimized.hpp:1978-1988`）**是死代码，无人发射** | **零覆盖** | **不一致** |
| 6 | **多生产者 / 多消费者** | **不成立** | `wakeChannelWaiter` 全代码库**只有一个调用点** `VMOptimized.hpp:1913`，且恒为 `true`（唤醒接收方）。**没有任何地方唤醒阻塞的发送方** | **零覆盖**。`test_channels` 全部是单协程 | **不一致** |
| 7 | **函数间传递** | **正确** | `test_channels` 第 5 节；P14 复核通过 | 有覆盖 | **不一致**（native 不支持） |
| 8 | **channel of channel** | 不支持（语法层拒绝） | `parser.hpp:1127-1146` `typeExpr()` 只吃「`chan` + 单个裸类型名」 | **零覆盖** | 两侧都拒绝，**这一项一致** |
| 9 | **select** | 未实现，但**报错正确** | `SemanticAnalyzer.hpp:398-399`；`VMOptimized.hpp:1990-2006` 响亮失败；`Compiler.hpp:2828` 从不发射 `OP_SELECT` | **零覆盖** | **一致**（两侧都明确拒绝） |
| 10 | **GC / 生命周期** | **存在 use-after-free** | `GC.hpp:186-224` `expandMarked` 只有 ARRAY/MAP/CLOSURE，CHANNEL 落到 `:222 default: break`；`GC.hpp:277` `sweep()` 执行 `delete[] mem` | **零覆盖** | **不一致** |

### 附：另外 4 个未在受审维度里、但实测存在的问题

| 问题 | 实测 | 根因位置 |
|------|------|---------|
| `len(ch)` / `cap(ch)` 对 channel **返回 0** | P07 `LEN: 0 / CAP: 0`（容量 10、已塞 1 个）；P25 `for i:=0; i<len(ch)` **静默零次循环** | `VMOptimized.hpp:1553+` `op_len` 只处理 ARRAY/STRING/MAP；`Compiler.hpp:1170` `cap()` 直接 `emit(OP_LEN)`（是 len 的别名） |
| 内建 `send` / `recv` **不是 channel 操作** | P20 `send(ch,5); recv(ch)` → 打印 `nil` | `Compiler.hpp:1206-1216` 发射 `OP_SOCK_READ` / `OP_SOCK_WRITE` |
| `v, ok := <-ch` **静默变成两个 nil** | P19 exit 0，打印 `V: nil OK: nil` | 无 comma-ok 实现；`var a, b := expr` 在 VM 上不是解构 |
| 向**非 channel** 收发**静默无操作** | P21 exit 0，两个 `SURVIVED` 都打出来了 | `VMOptimized.hpp:1905 / 1936-1939` 对非 CHANNEL 直接 `DISPATCH()` |

---

## 3. P0 清单

### P0-1 GC 把 channel 缓冲区里的对象回收掉 —— 可复现的 use-after-free / 进程崩溃

**根因**：`GC.hpp:186-224` `expandMarked()` 的 switch 只有
`ARRAY`(`:187`)、`MAP`(`:197`)、`CLOSURE`(`:210`)，
**没有 `CHANNEL` 分支**，CHANNEL 落到 `:222 default: break`。
于是 channel 对象的 `buffer`（`std::vector<Value>`，`Object.hpp:382`）**从不被标记**。
`GC.hpp:262-280` 的 `sweep()` 对未标记对象执行 `:277 delete[] mem` —— **真的释放**。

**对照实验**（同一份代码，只差「channel 缓冲区是不是唯一强引用」）：

| 探针 | 条件 | 6 次运行结果 |
|------|------|------------|
| **P30** | 200 个运行期字符串，**只被 channel 持有** | 5 次 exit 0，`OTHER` = 91 / 93 / 43 / 88 / 91（应有 0）；**1 次 `exit -1073741819` = `0xC0000005` 访问违例崩溃** |
| **P31** | 同样 200 个字符串，**同时被一个列表持有** | **6/6 全部 exit 0，`OTHER: 0`，`KEPT_LEN: 200`** |

判定依据是**无假设的长度直方图**（`PAYLOAD-` + `string(i)` 的长度按 i 位数只能是
9/10/11，分布 10/90/100，`OTHER` 必须为 0），不依赖任何预先猜定的正确输出。

**影响**：任何「把堆对象发进 channel，等一会儿再取出来」的写法都是未定义行为。
注意 `test_channels.eko` / `test_chan_type.eko` 全程发的是**整数和字面量字符串**，
所以现有测试永远碰不到这条路径 —— 这就是它零覆盖的原因。

### P0-2 阻塞的发送方永远不会被唤醒

**根因**：`wakeChannelWaiter(chan, recv_side)`（`VMOptimized.hpp:2838-2850`）按
`wait_chan_recv` 匹配等待方。全代码库**只有一个调用点**：
`VMOptimized.hpp:1913` `wakeChannelWaiter(chan, true)` —— 恒为 `true`，只唤醒**接收方**。
`op_chan_recv`（`:1932-1976`）在取走数据后**从不**调用 `wakeChannelWaiter(chan, false)`。

所以：发送方因满而挂起（`:1924-1929`）后，**没有任何路径能把它唤醒**。

**实测 P28**（缓冲 4，生产者要发 8 个，主协程收 8 个 —— 必须靠阻塞+唤醒才能走完）：
```
stdout: (空)
stderr: warning: 协程未在 5s 内全部结束，强制退出
exit  : 0
```
`Interpreter.hpp:644-646` 的 5 秒看门狗打印警告后**让进程以 0 退出**。
即：**死锁看起来像成功**。

### P0-3 `print(...)` 实参位置的 `<-ch` 不阻塞，静默返回 nil

同一个操作，**两种语法位置行为不同**：

| 探针 | 写法 | 结果 |
|------|------|------|
| P32 | `b := <-ch`（语句式） | `FIRST: 7` 后**正确阻塞** ✓ |
| P33 | `b := <-ch` + `close(ch)` | `FIRST: 7` 后**正确阻塞** ✓ |
| **P34** | `print("SECOND:", <-ch)`（**无 close**） | `FIRST: 7` / **`SECOND: `（nil）** ✗ 不阻塞 |

P34 与 P33 的唯一差别是接收的语法位置（**P34 根本没有 close**），
所以这个 bug **与 close 无关**，是接收操作本身在表达式位置退化成了「取不到就给你 nil」。

这条同时解释了两个更早的观察：
- 容量 1 的 channel 连续发 2 个 → 只打印第一行，程序**静默结束**
- 容量 1、收 2 次 → 只收到 1 个，第二次是 nil 而不是阻塞

**区域**：`Compiler.hpp:1540-1546`（`parseNot` 里的 `CHAN_RECEIVE` 分支）
与 `Compiler.hpp:1554` 起的 `parsePrint`。两者对同一个 `<-ch` 生成了不等价的序列。
精确机制（寄存器别名/生存期）我没有追到底 —— 需要追寄存器分配，
而 `Compiler.hpp` 归 struct 那条线所有，我不动。

### P0-4 无缓冲 channel 的语义是假的

`Object.hpp:403`：
```cpp
if (capacity > 0 && buffer.size() >= capacity) return false;
```
`capacity == 0` 时**整个判断被短路**，于是 send **永远成功** ——
`make(chan int, 0)` 实际上是**无界缓冲**，而不是零容量 rendezvous。

**实测 P08**：`make(chan int, 0)` 连续发 3 个再取 3 个，打印
`UNBUFFERED HELD ALL THREE: 1 2 3`。Go 语义下第一个 send 就该死锁。

后果：无缓冲 channel **不存在**。想模拟 rendezvous 写不出任何代码。

### P0-5 native 后端对 channel 的支持是零

- `interpreter/backends/eko_runtime.h`（67 KB）：**"chan" 出现 0 次** —— 没有任何 channel 运行时类型或操作
- `NativeBackend.hpp`：`TypeExpr` / `MakeChanExpr` 出现 **0 次**；唯一的
  `throw std::runtime_error("native backend: 不支持的表达式类型")` 在 `:1418`
- 实测：34 个探针里**每一个** channel 探针在 native 上 exit 1，且**连 `.gen.cpp` 都不生成**

**关于「69 例两端通过」**：72 个 golden 里 2 个是 channel 测试
（`test_channels`、`test_chan_type`），它们**都不在 69 里**。
72 − 69 = 3，第三个非 channel 用例归 struct 那条线。
**即「两端通过」这个数字完全没有覆盖 channel。**

---

## 4. 探针清单与独立判定依据

全部在 `test/agent-chanmin/`，判定依据写在每个文件头部，**先于运行**。
运行器：`build/agent-chanaudit/run_probes.py` / `rejudge.py`。

| 探针 | 独立判定依据 | VM 实测 | 判定 |
|------|------------|--------|------|
| P01 | 向 `chan int` 发 string 必须被拒 | 打印 `VALUES PRINTED: not an int 99`，exit 0 | **违规** |
| P02 | 类型表里是 `string` 不是 `str`，必须报错 | exit 1，`chan 后面必须跟一个类型名…` | 成立 |
| P03 | chan of chan 要么可用要么明确报错 | exit 1，定位到第二个 `chan` | 成立 |
| P04 | 无单向语法，必须语法错误 | **exit 0，打印 UNREACHABLE** | **违规** |
| P05 | 容量 10 发 10 → FIFO 得 1..10 | `FIFO10: 1 2 3 4 5 6 7 8 9 10` | 成立 |
| P06 | 溢出必须可察觉失败 | 只有 `before-overflow`，exit 0 | **违规** |
| P07 | len=1 cap=10 | `LEN: 0` / `CAP: 0` | **违规** |
| P08 | 无缓冲不能存下 3 个值 | `UNBUFFERED HELD ALL THREE: 1 2 3` | **违规** |
| P09 | 空 channel 接收不能穿透 | 只有 `before`，exit 0 | **违规** |
| P10 | 有接收方时无缓冲交接应成功 | `MAIN SENT 5` / `RECEIVER GOT: 5` | 成立 |
| P11 | close 后 send 必须 panic | `SURVIVED…`，exit 0 | **违规** |
| P12 | close 后先收 7 再收零值 | `FIRST: 7` / `SECOND: ` | 见 P0-3 |
| P13 | 重复 close 必须 panic | `SURVIVED…`，exit 0 | **违规** |
| P14 | 参数传入 / 返回传出 | `VIA PARAM: 11` / `VIA RETURN: 22` | 成立 |
| P15 | 4 生产者各 10 次 | **stdout 完全为空**，exit 0 | **违规** |
| P16 | select 未实现须编译期报错 | exit 1，`'select' 尚未实现` | 成立 |
| P17/P18/P22 | GC 后哨兵完好 | 通过 | **作废**（字面量在常量池，是 GC 根） |
| P19 | comma-ok 要么可用要么明确不支持 | exit 0，`V: nil OK: nil` | **违规** |
| P20 | 内建 send/recv 等价于 `<-` | `VIA send/recv: nil` | **违规** |
| P21 | 对非 channel 收发必须报错 | exit 0，两个 `SURVIVED` | **违规** |
| P23/P24 | 运行期对象活过 GC | 通过 | **假阴性**（小块释放后仍可读） |
| P25 | len(ch)=3 → 循环 3 次 | `LEN: 0` / `LOOP_TRIPTS: 0` | **违规** |
| P26 | 1 生产者 10 个 | **stdout 空**，exit 0 | **违规** |
| P27 | 2 生产者各 10 个 | **stdout 空**，exit 0 | **违规** |
| P28 | 生产者 8 > 缓冲 4 | **stdout 空**，exit 0，5s 看门狗警告 | **违规**（P0-2） |
| P29 | 200 个负载完好 | `INTACT: 62 / CORRUPT: 138` | **判定式本身写错**（长度假设不成立），由 P30 取代 |
| **P30** | 长度直方图，`OTHER` 必须为 0 | 5×exit 0 且 OTHER=43~93；**1× 访问违例崩溃** | **违规**（P0-1） |
| **P31** | 对照组，同一对象另有列表持有 | **6/6 干净**，OTHER=0 | 对照成立 |
| P32 | 空 channel 第二次接收应阻塞 | `FIRST: 7` 后阻塞 | 成立 |
| P33 | 语句式 + close，应阻塞 | `FIRST: 7` 后阻塞 | 成立 |
| **P34** | 实参式接收（无 close）应阻塞 | `SECOND: ` = nil，不阻塞 | **违规**（P0-3） |

原始记录：`build/agent-chanaudit/probe_results.txt`、`probe_results2.txt`、`verdicts.txt`

---

## 5. 明确结论

**chan 目前只是「单协程内简单收发能跑通」。** 具体地说：

**真正成立的（3 项）**
1. 单协程内、缓冲容量足够时的 FIFO 收发
2. channel 作为函数参数与返回值传递（引用语义正确）
3. `select` / `chan str` / `chan of chan` / 单向类型 的**拒绝路径**是干净的，错误信息可操作

**只做了一半的（3 项）**
4. 元素类型：名字能被解析，但**运行期零强制**（`ChannelObject` 没有类型字段）
5. 阻塞：语句式接收会阻塞；**表达式位置不阻塞**；cap=0 不阻塞；满缓冲发送会挂死
6. close：`OP_CHAN_CLOSE` 与其 VM handler 都写好了，但**没有任何发射点**，
   `close(ch)` 走的是 socket 内建，对 channel 是**静默无操作**

**完全没做（2 项）**
7. select（但报错正确）
8. native 后端的 channel 全部（运行时、AST 发射、类型检查，零）

**零覆盖的高危区域**
- GC 与 channel 的交互 —— **能崩进程**（P0-1）
- 任何多协程 + channel 的生产者/消费者模式 —— 主协程一 park 程序就静默 exit 0（P26/P27）
- `len`/`cap` 作用于 channel —— 静默返回 0，常见的 drain 循环静默零次执行

**关于「通过率」这个指标**
`test_chan_type.eko` 通过、`test_channels.eko` 通过，都不说明 chan 可用：
前者是我抓取输出生成的 golden，后者全程单协程 + 只发整数和字面量。
这两个文件恰好绕开了上面全部 5 个 P0 的触发条件。
在补上 P0 之前，**不建议把 chan 的通过率当作完成度指标对外汇报**。

---

## 6. 归属与建议（不含实现，本次只读审计）

`interpreter/` 下我一行未改。以下仅指出位置，供各条线自行取用。

| P0 | VM 侧位置 | native 侧位置 | 备注 |
|----|----------|--------------|------|
| P0-1 | `GC.hpp:186-224` 补 `CHANNEL` 分支遍历 `buffer` | `eko_runtime.h` 无 channel 运行时 | 需与 chan 主线（正在改 `Object.hpp`）协调 |
| P0-2 | `VMOptimized.hpp` `op_chan_recv` 补 `wakeChannelWaiter(chan, false)` | — | 单点改动，收益最大 |
| P0-3 | `Compiler.hpp:1540-1546` 与 `parsePrint:1554` 两条路径对齐 | — | 归 struct 线所有 |
| P0-4 | `Object.hpp:403` 的容量判断需区分 cap==0 | — | 语义变更，需先定义无缓冲语义 |
| P0-5 | — | `NativeBackend.hpp` 补 AST 遍历与发射 + `eko_runtime.h` 补 channel 运行时 | 工作量最大 |

另外两条与实现无关、但会持续误导后续判断的：

- `test/test_chan_type.expected` 是抓取生成的，建议**重写为人工判定**，
  否则它会一直「通过」并掩盖 P0。
- `Interpreter.hpp:644-646` 的 5 秒看门狗在超时时让进程 **exit 0**。
  只要有协程卡死，程序就长得像成功。这个退出码建议改成非 0 ——
  否则 P0-2 这类死锁在 CI 里永远是绿的。
