# B1：逃逸分析函数摘要

本批只交付**算法**，不接流水线。目标是让「默认无 GC」这条路上最难的一步有可测的
依据：编译器必须能提前知道「这个函数的形参会不会被带出去」。

- 实现：`interpreter/compiler/EscapeSummary.hpp`
- 验证：`test/verify_escape_summary.py`（纯标准库，无 pytest）
- 专项用例：`test/test_escape_summary.eko`、`test/test_escape_rec.eko`

设计依据是 `doc/CHANGE-DEFAULT-NOGC-AND-AOT.md` §4.4（先有摘要，再谈判定规则）
与 §3（`import gc` 才启用 GC）。

---

## 1. 摘要长什么样

```cpp
enum class EscapeKind : uint8_t {
    NONE,      // 可证明不逃逸 —— 唯一能走栈/arena 快路的取值
    STORES,    // 存进了一个比帧活得久的容器（全局、闭包捕获的变量…）
    RETURNS,   // 被 return 带出
    CAPTURES,  // 被 defer / 闭包捕获带出
    CROSSES,   // 传给了「会带出自己实参」的被调函数
    UNKNOWN,   // 判不出来 —— 保守按逃逸处理
};
```

序关系是 `NONE < STORES < RETURNS < CAPTURES < CROSSES < UNKNOWN`，
`strongerEscape()` 取更确定的那个。这是「多标 arena 比标错便宜」的直接编码：
只有 `NONE` 才允许走非逃逸路径，其余一律保守。

一个 `FunctionSummary` 记录：

| 字段 | 含义 |
| --- | --- |
| `params[i]` | 第 i 个形参的逃逸种类 |
| `hintParamMayHoldObject` | 标量形参钉死为 `NONE`（不参与 arena 决策） |
| `recursive` | **处在调用环里**（不只是自递归） |
| `captures` | 是否捕获外层局部量 |

## 2. 算法：溯源集合 + 工作表不动点

### 为什么不是「打逃逸位」

第一版给每个名字存一个 `EscapeKind`。实测卡在最基本的函数上：

```
func idp(p) { return p }     // 跑出来 p = NONE
```

因为 `return p` 这条 sink 需要**先有证据**说 p 逃逸，而证据只可能在 sink 处产生 ——
先鸡还是先蛋。

改成**溯源集合**（provenance set）就自然了：`prov[name]` 是一个「来源形参下标集合」。
第 i 个形参进帧时种下 `{i}`；只有在 **sink 点**才把集合非空的名字标成逃逸。
单调、可枚举，没有循环依赖。

### sink 点是有限的、可枚举的

`ReturnStmt`→RETURNS；`SendStmt` / `GoStmt`（全部实参）→STORES；
`DeferStmt`→CAPTURES；赋给全局或带溯源的容器→STORES；传给会带出形参的被调函数→CROSSES；
嵌套函数引用外层局部量→CAPTURES。

### 存进去的判定曾经错过一次

初版规则是「赋值目标是 Index/Member 就 STORES」。错的：

```go
var a = [1,2,3]; a[0] = n     // n 是 int，不逃逸；a 是本帧新建的局部容器
```

现在按**容器自己的寿命**判：全局 ⇒ STORES；局部且带溯源 ⇒ STORES；本帧新建 ⇒ 不逃逸。
索引表达式本身（`a[p] = 1`）只是读，不是 sink。

### 增量与收敛

- **增量**：函数摘要变了才通知调用者重算，不是每次全量重跑。
  118 个用例实测**重算总次数 309**，远小于「用例数 × 轮数上限」，这是增量性的直接证据。
- **收敛**：工作表不动点，起点是全 `UNKNOWN`（可靠的顶）。
  超过 `kMaxRounds = 64` 就退化为「全部按逃逸」并告警（`trunc`）。118 个用例 `trunc` 全为 0。
- **`recursive` = 调用环成员**，不是「调了自己」。用「从每个节点重复 DFS」判定。
  自递归会把带污点的形参标成 `CROSSES`（可靠，精度损失已记录在代码注释里）。
- 递归专项 `test_escape_rec`：funcs=8 / recursive=7 / rounds=11 / recomputes=11 / trunc=0，
  8 个函数的形参全部判对（`rec`/`isEven`/`isOdd`/`a`/`b`/`c`/`idp` = RETURNS，`fill` = CROSSES）。

## 3. opcode 与内建也要有摘要

只用 AST 覆盖不够：内建和 opcode 都能直接带出对象。`opcodeSummary()` 与
`builtinSummary()` 必须**穷举**。

仓库里 `OP_COUNT` = 206，但含空洞；真实 opcode **99 个**（`OP_NATIVE` 只存在于
`Opcode.hpp` L158 的注释里）。自检工具用 X-macro 枚举真实序号：

```
[1/4] opcode 摘要表覆盖自检
  opcode 覆盖自检 PASS（99）
  PASS: 0 uncovered
```

`uncoveredOpcodes()` 为空。AST 侧 38 个节点（17 Expr + 21 Stmt）全部被
`originsOf` / `walkStmt` 覆盖。

## 4. 验证结果（全部实测，无估算）

`python test/verify_escape_summary.py --verbose`

| 阶段 | 实测 |
| --- | --- |
| 用例总数 | 118（任务书写 74；套件在别的 session 变动过，脚本自己报这个差异） |
| 摘要产出 | 118 / 118，无崩溃 |
| 收敛 | 全部收敛，`trunc` 全 0 |
| 已知答案断言 | 21 / 21 通过 |
| 探针阳性对照 | PASS（argOut = 2，两条确定证据都被采信到） |
| 有效对比 | 118 / 118（无探针数据 0，插桩改变语义 **0**） |
| 一致 | 86 |
| 假阳性（摘要说逃逸、实测没被带出；安全方向） | 32 |
| **反向不一致（漏判）** | **0** |
| 一致率（含假阳性） | 118 / 118 = 100.0% |

`test/run_all_expected.py --target vm` → **76 cases: 76 passed / 0 failed**
（76 是当前套件实数；任务书写 74，差异同上）。
`tools/check-encoding.ps1` → exit 0。

### 关于那 32 个「假阳性」

摘要标了逃逸、探针没测到对象被带出帧。方向是安全的：多分配 arena，浪费一点内存。
根因是探针**不遍历堆**（见下），不是摘要标错。**反过来，探针说「被带出去了」
就是漏判的充分证据**，所以 0 个反向不一致这一项是可靠的。

## 5. 探针：实测，不是读代码猜的

`interpreter/core/`、`runtime/`、`vm/` 不在本批所有权内，所以插桩做在
`build/agent-b01/instrumented/` 这份**拷贝**上（`instrument()` 生成）。
探针状态唯一真源是 `build/agent-b01/EkoEscapeProbe.hpp`，逐字拷进镜像。

**判据只有两条确定证据**：

1. 该形参对象成了本帧交出去的返回值；
2. 该形参对象**新进**全局表（进帧时的全局快照里没有它）。

ekolang 里生命周期必然长于任何一次调用的存储只有这两处 —— 寄存器每帧重置，
局部量活不过调用者自己的帧。

### 走过两条死路，都写在代码注释里了

**(a) 拿寄存器判实参，没有信息量。**
`func Insert(k, v) { ... }` 被调用 `Insert("a", 1)`，k 是字符串：在 Insert 出帧那一刻
k **确实**出现在调用者的寄存器窗口里，因为传参寄存器此刻还没被覆盖。于是每个对象实参
都「活过被调帧」，连被调帧读都没读它的情况也算 —— `test_singleton` 因此报 3 个假漏判。
而为排除它加的修正（把进帧前的寄存器算作「已持有」）会让判据**恒为假**：
实参在进帧前必然已在某个寄存器里（就是从那儿传进来的）。
实测 118 个用例 + 一个刻意写的阳性对照，`argOut` **全是 0**。

恒假的探针和正确的探针，在「有没有漏判」这一列上输出**完全一样**。
所以有了 4a 阶段的**阳性对照**：判据不触发就直接 FAIL，不许拿那些 0 当证据。

**(b) 第一版挂在死代码上。** `EkoTask::leaveFrame(size_t)` 看着是出帧点，实际
`grep` 全文**零调用点**；真正跑在 `op_return` 里的是 `leaveFrameBase(caller_reg_base)`。
挂错的后果是 `survived` 全为 0 —— 看起来像「测不出任何逃逸」，实际是探针从没被调用。
而且不能在 `leaveFrameBase` 里直接扫：它拿不到返回值，而返回值在它之后才写进调用者窗口，
漏掉它等于把最主要的逃逸形式排除在测量之外。

### 校验器自己的 bug，被当成被测物的 bug

三次，都是同一类错误 —— 变量没控制住：

| 现象 | 真因 |
| --- | --- |
| 8 个用例报「语义被插桩改变」 | Lexer 从 **cwd 相对路径**加载 `keywords.json`（`Lexer.hpp` L818-822）。第一版给 probe 传 `cwd=MIRROR`、给 clean 传 `cwd=ROOT`。 |
| 3 个用例报「语义被插桩改变」 | 第一版只给 clean 加了 `--no-cache`，probe 读了上次留下的缓存字节码（缺 scheduler 标志），直接报「协程调度器没有启用」。 |
| 探针堆损坏（exit `0xC0000374`） | `curArgs()` 是普通全局，而 `go w()` 起的是真 OS 线程；A 线程在迭代、B 线程在 `clear()`。改成 `thread_local` + 粗锁。 |

现在比对的两方跑**同一个输入**（同 cwd、同 `--no-cache`），唯一变量只剩插桩。
「语义不变」的基准是 `probe_clean.exe` —— **同源**未插桩版；拿仓库的 `ekoc.exe` 比会把
「源码版本差异」和「插桩」混成两个变量。

### 插桩点（全部可删）

| 文件 | 位置 | 内容 |
| --- | --- | --- |
| `core/ObjectFactory.hpp` | 3 个 `return obj;` | 记分配 |
| `runtime/Task.hpp` | `enterFrame` | 绝对记录帧深 |
| `runtime/Task.hpp` | 新增 `eko_noteFrameArgs` / `eko_noteFrameExit` | 只读采集 |
| `vm/VMOptimized.hpp` | 4 个 `frame_pointer = call_stack.size() - argc` | 传实参起点 |
| `vm/VMOptimized.hpp` | 3 个 `leaveFrameBase` | 传返回值 + 全局快照 |
| `main.cpp` | `main` → `main_probed` | 打印 SURVIVED |

不动 computed-goto 的 dispatch 表（只加函数调用，不改标签布局）。

## 6. 探针覆盖不到的地方（如实列出）

- **不遍历堆**。对象被存进「已经长寿的另一个对象」（比如全局 map 的某一层）这种间接形式
  看不见。要覆盖就得读 GC 的对象布局，而 GC 正是被这套摘要驱动改造的组件 ——
  拿被测对象给自己当标尺，说服力反而更差。所以本测量是逃逸的**下界**，方向已知。
- 只覆盖 `ObjectFactory` 的 3 个 create 点。
- defer 路径的帧深记账有偏差（defer 帧与原函数帧的 `enterFrame` 不连续），
  defer 用例的判定精度低于普通调用。

## 7. 这一批没做的事

- **没接流水线**。摘要目前只被 `escape_summary.exe`（诊断工具）和验证脚本消费；
  编译器还不知道它存在。
- 没做「按摘要决定栈/arena」的分配规则 —— §4.4 要求先有摘要，规则是下一步。
- 没做跨函数的不动点缓存/序列化，摘要每次编译现算。

## 8. 踩过的坑索引（都在代码注释里，此处只列标题）

- `leaveFrame` 是死代码，挂上去探针永不触发
- 逃逸位模型在 `return p` 上自相矛盾 → 换溯源集合
- 存进容器的判定：看容器的寿命，不是看赋值目标是不是 Index
- `recursive` 要是调用环成员，不是自递归
- `vector<vector<...>>` 按帧深索引会越界（进帧深度 ≠ 出帧深度，主程序无根帧）→ 扁平表
- 探针状态必须 `thread_local` + 锁（`go` 是真线程）
- 校验器里 probe 与 clean 的 cwd / `--no-cache` 必须一致
- 插桩文本里 `}` 放在 `//` 注释之后会被吃掉，报出的却是 `class` 开头缺花括号
- `globals` 是非静态成员，成员函数里要写 `this->globals`
- `%` 优先级高于 `+`，拼接式当格式串会报 "not all arguments converted"