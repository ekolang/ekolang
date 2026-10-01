# B04 测试体系重建方案

> **性质:方案设计,本批未改任何代码。**
> **依据:** `doc/CHANGE-DEFAULT-NOGC-AND-AOT.md` §6(批次划分)/§7(默认路径覆盖 = 0)/§9(N1/N3/N6)
> **用户决定(原话):** 「现有 74 个用例都不声明 GC。新默认下它们该怎么处理?」
> → 「改成显式声明 GC,另建无 GC 的新用例。」
> **本批要做的事:把那个「0」变成可执行的清单。**
>
> 编写方:B04 线(只读实测,未参与实现)
> 基线:分支 `ai/20260930-204257-struct-chan-audit`,`ekoc.exe` sha256 前缀 `77a3bc5b32934841`

---

## §0 实测基线(全部实测,附命令)

### §0.1 用例数量:三个数字都对不上,必须说清

| 来源 | 数字 | 说明 |
|---|---|---|
| `CHANGE-DEFAULT-NOGC-AND-AOT.md` §7 | **74** | 文档写作时 |
| 本批开工第一次实测 `python test\run_all_expected.py` | **75** | 输出 `==== 75 cases: 75 passed / 0 failed (vm) ====` |
| 本批收尾实测(门禁扫描) | **76** | 并行线在测量期间又加了 1 个用例 |

**结论:门禁数字是移动靶。** 任何方案里写死用例个数的地方都必须改成
「从目录扫描」而不是常量 —— 这正是 `ci_check.py:140 discover()` 已经采用的做法,
本方案沿用它,不重新发明。

### §0.2 门禁现状:已经永久红灯

实测 `tools/ci_check.py:820`:

```python
hard = any(lv == "P0" for lv, _ in findings)
if hard or no_golden:
    code = 2
```

只要 `test/` 里有**任何一个** `.eko` 没有同名 `.expected`,门禁就 `exit 2`。
实测当前 **`no_golden` = 42 个**(`cmp` / `debug` / `probe_speed_*` / `test_bad` /
`test_closure` / 4 个 `nogc_lifetime_*` / ……)。

**这对 B04 是一条硬约束,不是背景知识:**
> **新加的无 GC 用例必须自带 `.expected`,第一天就得有。**
> 否则 B04 每加一个用例就把门禁的 exit code 从「本来就 2」推向「多一个欠账」,
> 而这个数字会出现在报告里被人当作进展读。

现存 4 个 `nogc_lifetime_*.eko` 正是反面教材:它们有源码、有注释、
连「预期」都写在注释里,但**没有 `.expected`,所以从不被任何 runner 跑到**。

### §0.3 `import "gc"` 已经实现(不是待做)

实测 `interpreter/core/GcOptions.hpp` + `interpreter/Interpreter.hpp`:

| 事实 | 位置 |
|---|---|
| 合法写法**只有** `import "gc";`(带引号 + 分号) | `Interpreter.hpp:358-381`,两种错法都实测 rc=1 |
| 优先级:**程序 import > 命令行 `--gc`** | `GcOptions.hpp:179-193` |
| 不注入源码,只置标志 `gcImportChangedStrategy_` | `Interpreter.hpp:412-414` |
| 保留名冲突(磁盘上有 `gc.eko`)直接报错 | `Interpreter.hpp:401-411` |
| 已有 2 个用例在用 import | `test_import.eko:1`、`test_native_gaps.eko:68` |

**`test_native_gaps.eko` 把 `import "math";` 放在第 68 行(文件中部)也能正常工作** ——
这一条实测数据直接支撑了 §3 的推荐做法。

### §0.4 4 格矩阵:全部实测,不是推导

用同一个分配压力程序(churn,3 万次数组分配),`-–gc-stats` 读出真实后端:

| 源文件 | 命令行 | `collections` | `bytes_freed` | `objects_alive` | 真实后端 |
|---|---|---|---|---|---|
| 不声明 | `--gc=mark-sweep` | **11** | 11525184 | 1755 | GC |
| 不声明 | `--gc=none` | **0** | 0 | 30003 | arena |
| 声明 `import "gc";` | `--gc=mark-sweep` | **11** | 11525184 | 1755 | GC |
| 声明 `import "gc";` | `--gc=none` | **11** | 11525184 | 1755 | **GC(命令行被覆盖)** |

第 4 行是本次实测最有价值的一格:**`--gc=none` 无法把一个显式声明了 GC 的程序跑成 arena。**
这正是 `GcOptions.hpp:185` 说的「不能让用户写下的 `import "gc"` 变成一句 ineffective 的声明」。
这一格必须被门禁钉住,否则有人日后「顺手让命令行赢」不会有任何测试报警。

---

## §1 三条改变方案形状的实测结论

### 结论 1:「无 GC」今天和未来不是同一个东西,不能混测

| | 今天 `--gc=none` | 未来默认路径 |
|---|---|---|
| 内存模型 | **全 arena,一个都不回收** | 逃逸分析:不逃逸→栈,逃逸→arena |
| 失败模式 | 内存只增不减 | 逃逸判定错误→**静默数据损坏** |
| 现状 | 已能跑通(A4 已结清) | 尚未存在 |

**只测 `--gc=none` 不能覆盖默认路径。** 它验证的是「arena 不崩」,
不是「逃逸分析判对了」。两者的失败模式完全不同 ——
arena 失败会 OOM(可见),逃逸分析失败会**静默踩内存**(`CHANGE-DEFAULT…md` §5)。

因此 §2 的套件必须**分两阶段**,并在用例注释里写明每个用例属于哪一阶段。

### 结论 2:末尾追加 `import "gc";` 对全部用例零影响(全量实测,非抽样)

对门禁内 **76 个**用例各做 3 个变体(控制组=字节级原样复制 / 末尾追加 / 开头插入),
固定 `ekoc.exe` 副本、跑前跑后比对 sha256 确认期间未被替换:

```
ekoc.exe 跑前=77a3bc5b32934841 跑后=77a3bc5b32934841 -> 期间未被替换，结果有效
门禁用例总数 = 76

  控制组 原样复制                74 / 76
  末尾追加 import "gc";         74 / 76
  开头插入 import "gc";         74 / 76

末尾追加导致状态变化(相对控制组)的用例: 0
开头插入导致状态变化(相对控制组)的用例: 0
```

唯一 2 个不通过的(`test_import` / `test_native_gaps`)在**控制组同样不通过**,
报错都是 `无法找到模块: math.eko` —— 是我的临时目录没有 `lib/` 邻居,
与 import 无关。补上 `lib/` 副本后实测:

```
方案A 临时目录+lib/副本   rc=0  out=[30 | 3]     与 golden 一致
方案A +末尾import        rc=0  out=[30 | 3]     与 golden 一致
```

**所以「加一行 import」这个动作本身是零风险的**,风险全部在
**运行器把文件放到哪** 上,见 §3.3。

### 结论 3:行号担忧在当前语料上不存在,但有两处真实依赖

- 实测:`test/*.expected` 里**含行号诊断(`[行:列]` / `line N`)的文件数 = 0**。
  故意写坏语法的 `test_bad` / `test_bad_bare` 都没有 `.expected`,天然不在门禁内。
- 真实依赖行号的只有两处,都不在语料 golden 上:
  1. `test/verify_divzero.py` —— 它**运行时生成**用例并断言 `[行:列]`。
     它生成的文件不受语料改动影响,但若将来要求它生成的用例也声明 GC,行号会移。
  2. `import` 两种错法的报错带 `[行:列]`(实测 rc=1,走 stderr 不走 stdout)。

---

## §2 无 GC 测试套件清单(全量,非抽样)

**命名**:`nogc_<维度>_<要点>.eko`,与现存 `nogc_lifetime_*` 同前缀。
**每个用例第一天就带 `.expected`**(§0.2 硬约束)。
**每个用例头部注释必须写**:阶段 A(`--gc=none`)还是阶段 B(默认路径)、
它覆盖的具体风险、以及它在两种模式下的预期。

### 维度 1:基础等价(8 例)

无 GC 与 GC 的 stdout 必须**逐字节相同**。这是整个 B04 的地基 ——
若等价性不成立,后面所有维度的判据都失去参照。

| 用例 | 内容 | 覆盖的具体风险 |
|---|---|---|
| `nogc_eq_scalar` | 整数/浮点/布尔全算术与比较 | 逃逸分析把标量误判成对象 |
| `nogc_eq_array` | 数组字面量、下标读写、`len` | 栈分配数组的槽位数算错 |
| `nogc_eq_map` | map 字面量、增删改查、遍历 | map 槽位预分配(`capacity = length*2 + 4`)在 arena 下失效 |
| `nogc_eq_string` | 字符串拼接、比较、索引、`len` | 字符串是最常见的逃逸源;拼接走 `StringObject::create` |
| `nogc_eq_nested` | 数组套 map 套数组,三层以上 | 嵌套对象的 arena 块跨分配 |
| `nogc_eq_ctrlflow` | if/while/for/switch 全分支 | 控制流改变逃逸判定的作用域边界 |
| `nogc_eq_closure` | 闭包创建、调用、多层嵌套 | 闭包对象本身逃逸(它总是要逃逸) |
| `nogc_eq_chan` | channel 收发、缓冲、关闭 | channel 缓冲队列是常驻结构,跨 goroutine |

### 维度 2:作用域边界(5 例)

局部对象在作用域退出后**不可用**。分「编译器必须拦住」和「运行时不得读到」两类。

| 用例 | 内容 | 覆盖的具体风险 |
|---|---|---|
| `nogc_scope_exit_unreachable` | 作用域外引用局部名 → **编译期报错** | 逃逸分析漏判,读已释放栈槽 |
| `nogc_scope_shadow_redeclare` | 内层 `x :=` 遮蔽外层 `x`,退出后读外层 | 遮蔽后栈槽复用错位 |
| `nogc_scope_loop_reuse` | 循环体内分配,循环外不引用,跑 1e5 次 | `CHANGE-DEFAULT…md` §4.4「循环体内分配不逃逸 → 复用同一块」被违反 ⇒ 越界写 |
| `nogc_scope_block_end` | `{ }` 块内声明,块后不可见 | 块级 arena(`using` 语义的前身)边界算错 |
| `nogc_scope_defer_ref` | `defer` 里引用即将销毁的局部对象 | `CHANGE-DEFAULT…md` §3.3 表格第 4 行;defer 必须在对象仍存活时执行 |

### 维度 3:逃逸判定(8 例)

覆盖用户点名的 4 项(返回值 / 存 map / 闭包捕获 / 跨 goroutine),各给 2 例。

| 用例 | 内容 | 覆盖的具体风险 |
|---|---|---|
| `nogc_escape_return_array` | 局部数组经 `return` 返回后使用 | 返回值逃逸未被发现 ⇒ 栈内存被后续帧覆盖 |
| `nogc_escape_return_nested` | 返回 map,值是另一个局部数组 | 逃逸链:A 逃逸 ⇒ A 引用的 B 也必须逃逸 |
| `nogc_escape_store_map` | 局部数组存进要返回的 map | 存 map 必逃逸(`§4.2` 列为不可静态判定项) |
| `nogc_escape_store_field` | 局部对象存进 struct 字段,struct 返回 | 字段逃逸路径未覆盖 |
| `nogc_escape_closure_capture` | 闭包捕获局部数组,闭包返回后调用 | 捕获物逃逸;闭包不逃逸则捕获物可不逃逸 |
| `nogc_escape_closure_nested` | 闭包捕获 + 再捕获(两层) | 多层 upvalue 链上的逃逸传播 |
| `nogc_escape_goroutine_send` | goroutine 内使用创建者作用域的局部对象 | `§3.3` 表格第 3 行「必须逃逸 → arena」 |
| `nogc_escape_chan_send` | 局部对象经 channel 发给另一个 goroutine | channel 是静态不可判定的逃逸通道 |

> 现存 `nogc_lifetime_escape.eko` 已覆盖「存 map 后返回」的**编译期**拒绝,
> 但无 `.expected`、不在门禁内。B04 应给它补 golden,并把本表的
> `nogc_escape_store_map` 与它区分开(本表测运行时正确性,它测编译期拒绝)。

### 维度 4:别名可见性(6 例)

`CHANGE-DEFAULT…md` §5 明确这是**硬语义**,且 arena 引入新的静默损坏风险。

| 用例 | 内容 | 覆盖的具体风险 |
|---|---|---|
| `nogc_alias_write_through` | `q = p; p[3] = 4` 后读 `q[3]` == 4 | 用户点名的核心语义。§5 原文指出搬移会让这条失效 |
| `nogc_alias_two_refs_mutate` | 两个别名交替写,两边都读 | 同一对象被两个栈槽引用时的写可见性 |
| `nogc_alias_map_value_ref` | 从 map 取出的数组修改后再取 | 引用语义被误实现成值语义(拷贝) |
| `nogc_alias_arena_adjacent` | 连续分配两个**逻辑无关**对象,交替读写,跑 1e5 次 | **§5 点名的静默数据损坏**:arena 相邻块边界算错 ⇒ 两对象互踩,永不报错 |
| `nogc_alias_append_no_move` | `append` 后旧别名仍指向原对象且内容正确 | `append` 触发搬迁 ⇒ 别名悬空 |
| `nogc_alias_closure_capture_ref` | 两个闭包捕获同一局部对象,交替写 | upvalue 共享 ⇒ 必须是同一个对象,不能各拷一份 |

### 维度 5:arena 耗尽(6 例)

要求**受控 OOM,不是段错误**。

| 用例 | 内容 | 覆盖的具体风险 |
|---|---|---|
| `nogc_oom_controlled` | 持续分配直到耗尽,断言是 `OutOfMemoryError` 且 rc 明确 | 现状 `gc_oom.eko` 在 VM 下实测 rc=`0xC00000FD`(栈溢出)⇒ 现状**不满足**,这正是要修的 |
| `nogc_oom_small_block` | `--gc-arena-size` 调到 64KB 跑同一程序 | 小块下 bump 指针边界更容易错 |
| `nogc_oom_alloc_zero` | `alloc(0)` 的返回值与后续分配不冲突 | `IAllocator` 契约里的 `alloc(0)` 约定 |
| `nogc_oom_align_16` | 连续分配并检查每个指针 16 字节对齐 | §4.3:标记位方案**依赖 ≥16 字节对齐**,不满足则 GC 会扫到野指针 |
| `nogc_oom_adjacent_no_overlap` | 连续 N 次 `alloc`,校验区间两两不相交且单调递增 | §5 的 `IAllocator` 新契约逐字验证;这是静默损坏的唯一自动化防线 |
| `nogc_oom_no_free_in_none` | 断言 `--gc=none` 下 `bytes_freed` 恒为 0、`collections` 恒为 0 | 防止「arena 偷偷回收了」这种比不回收更糟的行为 |

### 维度 6:常驻对象(5 例)

| 用例 | 内容 | 覆盖的具体风险 |
|---|---|---|
| `nogc_root_globals` | 全局变量持有数组/map,程序末尾读取 | `VMOptimized.hpp:101 globals` 在无 GC 下必须活到结束 |
| `nogc_root_constants` | 常量池里的对象被反复引用到末尾 | `VMOptimized.hpp:100 constants` 同上 |
| `nogc_root_string_intern` | 反复用作 map 键的字符串活到末尾 | 字符串驻留表在 arena 下的归属 |
| `nogc_root_survives_churn` | 建好 globals 后跑大分配循环,末尾 globals 仍正确 | 根对象被后续 bump 分配**覆盖** —— arena 下最隐蔽的一类损坏 |
| `nogc_root_gc_parity` | 同一程序在 GC 模式与 arena 模式下 globals 读出相同 | 两种模式对根集合的定义一致 |

### 附加:模式断言探针(1 例)

| 用例 | 内容 | 覆盖的具体风险 |
|---|---|---|
| `nogc_mode_oracle` | 分配压力足够大,断言 `--gc-stats` 的 `collections` / `objects_alive` | **门禁自身的前提**:证明某个用例真的跑在指定后端上 |

**为什么必须单独做:** 实测小程序的 `--gc-stats` 在两种策略下**逐字节相同**
(`collections: 0` / `objects_alive: 4`,两种模式都一样),因为根本没触发回收。
只有分配量足够大才有区分度(实测 11 vs 0 / 1755 vs 30003)。
所以模式断言**不能**挂在普通用例上,必须是一个专门的、分配量已知的探针。

### 汇总

| 维度 | 用例数 | 阶段 A 可写 | 阶段 B 才可写 |
|---|---|---|---|
| 1 基础等价 | 8 | 8 | 0 |
| 2 作用域边界 | 5 | 2 | 3 |
| 3 逃逸判定 | 8 | 1 | 7 |
| 4 别名可见性 | 6 | 4 | 2 |
| 5 arena 耗尽 | 6 | 6 | 0 |
| 6 常驻对象 | 5 | 4 | 1 |
| 模式断言 | 1 | 1 | 0 |
| **合计** | **39** | **26** | **13** |

**阶段 A = 今天就能写并跑的 26 例;阶段 B 必须等 B2 逃逸分析落地。**
13 例阶段 B 用例在 B2 落地前**无法写出有意义的判据** —— 现在写只能写出
「断言一个还不存在的编译错误」,那是占位符,本方案禁止。

---

## §3 76 个用例声明化的具体做法

### §3.1 成本实测

| 项 | 实测值 |
|---|---|
| 单文件增量 | **+13 字节**(`import "gc";` 12 字符 + 换行) |
| 76 文件合计 | **+988 字节** |
| 对 stdout 的影响 | **0**(`CHANGE-DEFAULT…md` §0.3 全量实测:0 个用例状态变化) |
| 对行号的影响(末尾追加) | **0** —— 追加在文件末尾,其上所有行号不变 |
| 对行号的影响(开头插入) | 全部 +1(实测 `pre` 变体的报错行号逐一 +1,如 `test_t7a` `[3:5]`→`[4:5]`) |

### §3.2 推荐:末尾追加,不是开头插入

**选末尾追加的三个理由,全部有实测支撑:**

1. **行号零位移。** 开头插入会让每个用例的所有后续行号 +1,
   虽然当前语料没有 golden 断言行号(§1 结论 3),但这是把一个
   「现在没事」变成「将来一碰就炸」的改法。末尾追加没有这个尾巴。
2. **import 本来就可以放文件中部。** 实测 `test_native_gaps.eko:68`
   的 `import "math";` 在第 68 行正常工作。
3. **预处理按 token 顺序扫描。** `Interpreter.hpp:339-392` 从头扫,
   位置不影响识别;只有 `Compiler` 的跳过分支需要分号收尾,末尾追加天然带分号。

**唯一约束:** 文件末行不能处于未闭合的多行结构内(未闭合字符串 / 未闭合括号块)。
**处置:逐例用解析器验证,不靠目测。** 判定方法 = 追加后的临时文件
必须 rc=0 且 stdout 与 golden 一致 —— 这正是 §1 结论 2 已经跑过的那 76×3 验证,
把它的判据固化进新增的运行器即可。

### §3.3 更省事的做法:运行时合成,一个字节都不改语料

**这是本方案最推荐的做法,优先级高于 §3.2。**

新建 `test/run_gc_matrix.py`(不动 `run_all_expected.py`,遵守禁令):

```
对每个门禁用例:
    1. 把 test/<name>.eko 复制到临时工作区
    2. 在副本**末尾**追加 'import "gc";'
    3. 用**固定副本**的 ekoc.exe、cwd=ekolang 跑
    4. stdout 与原 .expected 逐字节比对(沿用 is_unordered 标记)
```

**收益:**
- 语料零改动 → §3.1 那 988 字节也不存在了
- 不需要动任何 `.expected`
- 同一份语料**天然可跑两种模式**:「带 import 的副本」= GC 模式,
  「原文件」= 默认路径 —— 这是 §4 双模式交叉门禁的免费副产品
- §1 结论 2 已经证明这个机制 76/76 可行

**实测出来的三个硬约束(不写下来一定踩):**

| 约束 | 实测现象 | 处置 |
|---|---|---|
| **临时工作区需要 `lib/` 邻居** | `test_import` / `test_native_gaps` 报 `无法找到模块: math.eko`(`math.eko` 在 `test/lib/math.eko`) | 临时工作区里复制一份 `lib/`。实测补上后两者 rc=0 且与 golden 一致 |
| **cwd 必须是 `ekolang` 或 `ekolang/test`** | 同一文件、同一 exe,cwd=`litematica-preview` 时 7 个用 `+=` 的用例假失败,cwd=`ekolang` 时全过 | 运行器显式 `cwd=ekolang`,不依赖调用者的 cwd |
| **必须固定 ekoc.exe 副本** | 并发 session 换 `interpreter/ekoc.exe`(实测本批期间 sha 变过一轮)会让整轮结论作废 | 跑前跑后比对 sha256,不一致直接判本轮无效 |

> 这三条都是本批**实际踩过**的,不是预防性条款。第一版测量脚本正是因为
> 没固定 exe、cwd 不对、漏了 `is_unordered`,得出了「追加 import 会让 10 个用例失败」
> 的**错误结论** —— 加上控制组才定位到真凶。

### §3.4 哪些用例**不该**声明 GC

| 用例 | 理由 |
|---|---|
| `nogc_*`(全部,含现存 4 个) | 它们**就是**无 GC 用例,声明了就自相矛盾 |
| `test_import` | 测 import 机制本身。加 `import "gc"` 会让它同时测两件事,失败时无法归因 |
| `test_native_gaps` | 同上(`:68` 已有 `import "math"`,已足够验证 import 路径) |
| `test_bad` / `test_bad_bare` | 故意坏语法,无 `.expected`,不在门禁内,不动 |
| `test_goroutine` 等并发用例 | 已带 `// diff: unordered` 标记,按内容集合比对;加 import 不改变并发语义,但也无收益 |
| 未来的**阶段 B** 用例 | 它们测的正是默认路径,声明 GC 会把它们变成 GC 用例 |

**判据(可自动化):**
```
若  basename 以 nogc_ 开头            → 不声明
或   源码含 import "math" / import "  → 不声明(它已经在测 import 路径)
或   该用例的断言依赖编译期错误        → 不声明(错误路径与内存策略无关)
否则                                  → 声明
```

---

## §4 门禁设计

### §4.1 4 格矩阵与判据

**注意:这不是「声明 × 不声明 × `--gc=none` × 默认」的笛卡尔积。**
实测(§0.4)证明**声明与命令行不是正交的** —— 声明赢。所以真值表是:

| 格 | 源文件 | 命令行 | 实际后端(实测) | 判据 |
|---|---|---|---|---|
| **A** | 已声明 | `--gc=mark-sweep` | GC | stdout == golden |
| **B** | 已声明 | `--gc=none` | **GC**(实测 `collections=11`) | stdout == golden **且 探针显示 `collections>0`** |
| **C** | 不声明 | `--gc=mark-sweep` | GC | stdout == golden(兼容性回归) |
| **D** | 不声明 | `--gc=none` | **arena**(实测 `collections=0`) | stdout == golden **且 探针显示 `collections==0`** |

**B 格是这套设计的核心。** 它唯一的作用就是钉死
「命令行不能覆盖显式声明」。一旦有人把 `GcOptions.hpp:205-209` 的优先级反过来,
B 格的探针立刻从 `collections>0` 变成 `0`,门禁报警。
**没有 B 格,这个反转是完全静默的。**

**格 C 的定位:** 声明化之后,C 格在语料上会空置(没有不声明的文件了)。
保留它是为了给 `--gc=mark-sweep` 这个逃生舱留一个回归位。
**处置建议:** 显式保留 `run_gc_matrix.py` 跑 C 格的能力,
但用 `--gc=none` 合成的「去 import 副本」来喂它 —— 不额外增加文件。

### §4.2 模式断言怎么落地

**不能靠 `--gc-stats` 的默认输出,实测它对小程序无区分度。**
唯一可靠做法:

1. `nogc_mode_oracle` 探针保证分配量足够(实测 3 万次分配能让 GC 触发 11 次回收)
2. 门禁解析 `--gc-stats` 的 `collections` / `objects_alive`,与该格的预期比对
3. 探针的断言**不能写成 `.expected`**(stdout 里没有这些数字),
   必须由运行器解析 stderr 后判定 → 运行器要新增这一小段解析

### §4.3 P0-3:防止「用改 golden 让测试变绿」

**威胁已核实,不是假想:**

| 工具 | 实测行为 |
|---|---|
| `test/gen_expected.py:22-25` | **先写 `.expected`,再检查 rc** —— 程序失败也照样把错误输出写进 golden,然后才 exit 1 |
| `test/mkexpected.py:46` | 先无条件用 VM 输出覆盖 golden,之后才跑 native 对比并报 DIVERGED |

**即:任何一次「手滑跑一下 gen_expected」都能把当前错误行为固化成基线。**

四道防线,按性价比排序:

#### 防线 1(最高性价比,改动最小):golden 覆盖必须显式 `--force`

改 `gen_expected.py` / `mkexpected.py`:**默认只允许新建,不允许覆盖已有 `.expected`**,
覆盖必须显式加 `--force`。
- 改动量:两个脚本各加 3~5 行
- 直接堵死「顺手跑一下」这个最主要的入口
- **不在禁令内**(禁令只针对 `run_all_expected.py` 和任何 `.expected` 本身)

#### 防线 2:golden 哈希清单

新增 `test/.expected-manifest.json`,记录每个 `.expected` 的 sha256。
门禁每次重算并比对,不一致 → **P0,exit 2**。
- 改 golden 必须同时改清单,而清单的 diff 在 review 里极其显眼
- 清单本身也进版本控制,谁改都能看到

#### 防线 3:三源交叉,把 golden 从「唯一真相」降级

一个用例的 stdout 应同时被三个**互相独立**的源验证:

| 源 | 抓什么 |
|---|---|
| `.expected`(人工审过的黄金) | 抓「两端一起错」 |
| native 后端(`--target=native`) | 抓 VM 单侧漂移 |
| 另一内存模式(§4.1 的 B/D 交叉) | 抓「只有某一种内存模式才暴露」的错 |

三者一致才算通过。**只改 golden 最多改对三个源里的一个,另外两个立刻报警。**
这与 `run_all_expected.py` 头部注释里「native_diff 两端一起错时互相印证等于没验证」
是同一个道理,只是把第三个源换成了「另一内存模式」。

#### 防线 4:双模式敏感性抽查(动机层面的根除)

每轮门禁随机(或按 seed 固定地)抽 K 个门禁用例,
用**去 import 副本**跑 `--gc=none`,与 golden 比对。
若某个用例在两种模式下 stdout **不同** → **P0**。

- 报 P0 的含义不是「测试坏了」,而是「**这个用例偷偷依赖了 GC**」——
  它以后在默认路径上就是假绿
- 这一条把「改 golden」的**动机**消灭掉一半:
  你没法只改 golden 就让两个模式都绿,除非你把**用例本身**改对

**四道防线的落地顺序:** 1 → 2 → 4 → 3。
防线 1 和 2 是纯新增、零风险、当天可做;防线 3 和 4 需要 `run_gc_matrix.py` 先存在。

---

## §5 排期

```
B4.0  语料与工具地基 ────────────────────────┐
   ├─ B4.0.1 防线1:gen_expected/mkexpected 加 --force   ✅ 独立,当天可完
   ├─ B4.0.2 防线2:.expected-manifest.json + 门禁校验      ✅ 依赖 B4.0.1(清单需覆盖 --force 产生的变更)
   └─ B4.0.3 run_gc_matrix.py 骨架(合成副本 + 固定 exe + cwd + is_unordered)  ✅ 独立,最长
        │                                    │
        ▼                                    ▼
B4.1  声明化(§3.3)                    B4.2  阶段A 无GC套件(26例)
   └─ A/B/C 三格接入 run_gc_matrix          └─ 依赖 run_gc_matrix 骨架
                                              (共用合成/比对/模式断言机制)
        │                                    │
        └──────────────┬─────────────────────┘
                       ▼
              B4.3  B格 + 探针 + 防线4(双模式交叉)
                       │   ⚠ 依赖 §4.1 的模式断言机制
                       ▼
              B4.4  13 例阶段B套件
                       │   ⚠⚠ **必须等 B2 逃逸分析落地**,否则写不出有意义判据
                       ▼
              B4.5  门禁全量接入 ci_check.py
                       ⚠ 与其他线争用 tools/ci_check.py,需独占窗口
```

**可并行的:**
- B4.0.1 ∥ B4.0.3(不同文件)
- B4.1 ∥ B4.2(共用骨架后,各自只写用例)
- B4.2 的 6 个维度内部彼此独立,可再拆 6 条

**有硬依赖的:**
- B4.0.2 → B4.0.1(清单要记录 `--force` 产生的合法变更)
- B4.1 / B4.2 → B4.0.3(都靠骨架)
- B4.3 → B4.2(探针来自 B4.2)
- **B4.4 → B2**(外部依赖,不在 B04 内部控制)

**与其他线的冲突面:**

| 文件 | 冲突线 | 处置 |
|---|---|---|
| `tools/ci_check.py` | 多线共用 | B4.5 需独占窗口;B4.0~B4.4 全部不碰它 |
| `test/run_all_expected.py` | 多线共用 | **全程不动**(遵守禁令);新逻辑一律放 `run_gc_matrix.py` |
| `interpreter/ekoc.exe` | 并发替换 | 运行器固定副本 + sha256 前后校验 |
| `test/*.eko` | 其它线在加用例 | 用例名一律加 `nogc_` 前缀,零重名风险 |

---

## §6 待验清单(本批没有实测数据,不下结论)

| 编号 | 待验项 | 为什么现在验不了 | 谁能验 |
|---|---|---|---|
| **V1** | 13 例阶段 B 用例的判据 | B2 逃逸分析未落地,「应该报什么错」无从判断 | B2 落地后 |
| **V2** | `--gc=none` 下 arena 耗尽是受控 OOM 还是段错误 | 只实测了压力程序**未耗尽**的情形;耗尽需要构造大分配,本批未构造 | B4.2 阶段 A |
| **V3** | `nogc_alias_arena_adjacent` 能否真的撞出边界 bug | 需要 arena 空闲块复用才有触发条件;当前 `ArenaAllocator` 的块管理策略未逐行审 | B4.2 |
| **V4** | 16 字节对齐在 arena 下是否处处满足 | §4.3 记的 M1-B 线待修 bug(`ArenaAllocator.hpp:189` 指针比较缺 cast)未修 | M1-B 线 |
| **V5** | `ci_check.py` 全量耗时与 `--quick` 行为 | 实测 `--quick` **300 秒超时未完成**,本批未查明是慢还是卡 | 独占窗口时 |
| **V6** | native 后端能否跑 §2 的用例 | `CHANGE-DEFAULT…md` §2.7 列了 3 项硬阻塞 | B3 |
| **V7** | 76 个用例的声明化后 `native_diff.py` 是否仍全绿 | 需要 native 后端可用 | B3 之后 |
| **V8** | `verify_divzero.py` 是否需要同步声明 GC | 它运行时生成用例并断言 `[行:列]`,但当前无数据表明它需要 GC | B4.1 |

---

## §7 本批改动清单

**代码改动:0 个文件。**
**`.expected` 改动:0 个文件。**
**新建:1 个文件** —— `doc/b04-test-rebuild-plan.md`(本文)。

测量脚本写在 `%TEMP%\opencode\`,未进仓库。
测量过程只读 `test/` 与 `interpreter/ekoc.exe`,
所有临时副本建在 `%TEMP%` 并在 `finally` 中清理。

**未执行任何 git 写操作**(commit / add / reset / stash 均无)。
