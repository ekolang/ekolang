# B04 维度 4「别名可见性」实测结论

> **性质:** 实测报告 + 2 例阶段 B 的调研结论。本批**没有改动任何实现代码**。
> **基线 exe:** `build/baseline/ekoc.exe`
> sha256 = `1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79`
> 每一批测量**跑前跑后各校验一次**，全文记录均为该 exe 的输出。
> **双模式:** 每例都跑 `--gc=none`(arena) 与 `--gc=mark-sweep`(GC) 两遍，
> 两遍 stdout **逐字节相同**（下文每例都标了 sha 前 16 位）。
>
> 相关文件:方案 `doc/b04-test-rebuild-plan.md` §2 维度 4 / §6 待验清单 V3。
> 风险来源:`doc/CHANGE-DEFAULT-NOGC-AND-AOT.md` §5。

---

## §0 一句话结论

**维度 4 的 6 例里,4 例今天写成(其中 1 例从方案标的阶段 B 改判为阶段 A,依据实测),
2 例只做调研。** 别名语义本身在 arena 与 GC 两种后端下**都已经是正确的引用语义**,
本轮没有撞出任何别名/arena 边界缺陷 —— 但 **V3 说的「触发条件」在这个实现里根本不存在**,
这一条比「跑通」更重要,单独记在 §3。

| 用例 | 方案阶段 | 实测判定 | 交付物 |
|---|---|---|---|
| `nogc_alias_write_through` | A | 成立,已写 | `.eko` + 手写 `.expected` |
| `nogc_alias_two_refs_mutate` | A | 成立,已写 | `.eko` + 手写 `.expected` |
| `nogc_alias_arena_adjacent` | A | 成立,已写 | `.eko` + 手写 `.expected` |
| `nogc_alias_closure_capture_ref` | **B** | **改判 A**(依据见 §2.4) | `.eko` + 手写 `.expected` |
| `nogc_alias_map_value_ref` | B | 阶段 B 依赖成立,只调研 | 无 `.eko`,见 §2.5 |
| `nogc_alias_append_no_move` | B | **前提不成立**,见 §2.6 | 无 `.eko`,见 §2.6 |

---

## §1 交付的 4 例:已进 `test/`,第一天就带 `.expected`

`.expected` **全部手写**,没有用 `gen_expected.py` / `mkexpected.py` 生成。
手写值与实跑输出**逐字节一致**这件事本身是判据的一部分 —— 如果我手推错了,
基线会不匹配,而那说明我对语义的理解有问题,不是说明基线该改成实跑输出。

### 1.1 交付清单与实测数据

| 用例 | 阶段 | arena / GC 两模式 stdout sha(前16) | VM 耗时 |
|---|---|---|---|
| `nogc_alias_write_through` | A | `74337a66a1b74ea3` | 32ms / 19ms |
| `nogc_alias_two_refs_mutate` | A | `c12e714567f5505a` | 30ms / 14ms |
| `nogc_alias_arena_adjacent` | A | `72f0f419994174be` | 94ms / 91ms |
| `nogc_alias_closure_capture_ref` | **A(改判)** | `0f1538399672ee09` | 46ms / 30ms |

耗时最重的 `nogc_alias_arena_adjacent`(10 万轮交替写 + 2 万对新建对象)是 **94ms**,
对 `run_all_expected.py` 的 `TIMEOUT_VM = 8` 有约 **85 倍**余量 —— 16 条线并发抢 CPU
时也不会误报超时。

### 1.2 门禁实测(不是推导)

```
$ python test\run_all_expected.py --only nogc_alias
==== 4 cases: 4 passed / 0 failed (vm) ====

$ python test\run_all_expected.py
==== 87 cases: 87 passed / 0 failed (vm) ====
```

`no_golden` 硬约束实测:**42 → 42,没有增加**(开工时扫描为 42,交付后复扫仍为 42;
`test/` 下 `.eko` 从 118 涨到 129,但增量全部来自其它并行线)。
4 个新用例**全部**在扫描当天就带同名 `.expected`。

### 1.3 非空洞性(变异测试)—— 这一节是本批最该被看的部分

`.expected` 钉住 stdout 有一个已知威胁(方案 §4.3 防线 3):**改用例和改基线可以互相抵消**。
所以对每例做了 8 个语义变异,确认「用例错了基线一定红」,而不是「用例怎么改都红」:

| 用例 | 变异 | 结果 |
|---|---|---|
| `write_through` | 别名换成独立数组 | **抓到** |
| `write_through` | map 别名换成独立 map | **抓到** |
| `two_refs_mutate` | 第二个引用换成独立数组 | **抓到** |
| `arena_adjacent` | 令 B 的哨兵值域与 A 重合(模拟互踩) | **抓到** |
| `arena_adjacent` | 回读判据放宽 1(会掩盖差 1 的边界错) | **抓到** |
| `closure_capture_ref` | 读闭包不再共享捕获对象 | **抓到** |
| `closure_capture_ref` | 写闭包不再改帧里的 box | **抓到** |
| `closure_capture_ref` | 身份判据取反 | **抓到** |

8/8 全部被抓。其中第 5 条特意构造:它证明本用例的回读判据**没有富余**,
即「只差 1 的边界错」也一定会被基准线发现,不会因为哨兵值取得巧而蒙混过关。

---

## §2 逐例结论

### 2.4 `nogc_alias_closure_capture_ref`:方案标的阶段 B,**实测改判阶段 A**

**派单要求「先实测,实测为准」。实测结论:无 GC 下 upvalue 共享已经正确,
且不依赖逃逸分析 —— 判阶段 A,今天写。**

实测证据(就是本用例本身,`--gc=none` 下):

```
  after bump 0 : peek() sees box[1] = 10
  ...
box escaped its frame = [5, 50]
  after w: frame sees 8  rd sees 8
  id1() == id2() -> true
  id1() == box   -> true
```

三条关键观察:

1. **同级闭包交替写共享可见**:`bump()` 写、`peek()` 立刻读到,5 轮全对。
2. **帧本身也看到同一个对象**:`after w: frame sees 8` 是最关键的一行。
   如果 upvalue 是「按值拷贝一份」,`w` 改完之后**帧侧**的 `box` 会停在 7。
   帧侧跟着变 ⇒ `w` 与帧共享同一块存储,不是两份拷贝。
3. **捕获对象活过创建它的帧**:`expose()` 把 `box` 带出 `counter()`,
   外面读到 `[5, 50]`,与帧内累积一致。

**为什么它不依赖 B2 逃逸分析(这是改判的理由,不是「顺手就写了」):**
逃逸分析要回答的是「这个对象该放**栈**还是放**arena**」,即**放置位置**;
upvalue 共享要回答的是「两个闭包**指向同一块存储**」,即**共享性**。
共享由捕获本身保证,与对象放在哪儿无关。所以 B2 落地**不需要**修改本用例,
落地后应当仍然通过。

**两条实测出来的语言约束(本用例的写法是被它们逼出来的,不是风格选择):**

| 约束 | 实测 | 对写法的后果 |
|---|---|---|
| **没有匿名函数字面量** | `var f = func(){...}` 是语法错 | 捕获只能靠「函数内声明具名函数」触发(既有记录见 `test_escape_summary.eko` 第 11 节) |
| **闭包不能经变量调用** | `f := mk(); f()` → `错误: 未定义的函数 'f'` | 两个闭包只能**在创建它们的帧内按名字直接调用**,无法把闭包本身传出帧外来交替调用 |

第二条的连带处置:本用例的「交替调用」在帧内完成,另用 `expose()` 把**捕获的对象**
(不是闭包)带出帧外,证明它活过了创建它的帧。这是这个语言里能做到的最强形态,
更强的形态(把闭包存进 map 取出后调用)在这个语言里**写不出来**。

### 2.5 `nogc_alias_map_value_ref`:阶段 B 的依赖成立,只调研,不建 `.eko`

方案把它列为阶段 B(依赖 B2)。**调研确认这个依赖是真的**,不是标注保守。

今日 `--gc=none` 下引用语义**完全正确**(arena / GC 两模式输出逐字节相同):

| 探针 | 实测结果 |
|---|---|
| 从 map 取出数组 → 改 → 再取 | `[111, 2, 3]` —— 改可见,**不是拷贝** |
| 经 map 原地改 → 再取出 | `[111, 222, 3]` —— 双向可见 |
| 身份 `m["arr"] == v2` | `true` |
| 跨函数边界(参数传入、函数内改) | `[111, 222, 333]`,map 侧同步 |
| 三层嵌套 map→map→数组 | `[999, 7, 7]`,身份 `true` |
| 数组套数组取内层改 | `holder[0]` → `[42, 1]` —— **浅拷贝,内层共享** |
| map 套 map | `8080`,身份 `true` |

**所以「引用语义被误实现成值语义(拷贝)」这个风险今天不存在。**
阶段 B 的依赖点在于**别的地方**:未来默认路径要靠逃逸分析决定「局部数组存进 map
之后放栈还是放 arena」。若逃逸分析判它不逃逸而放上栈,map 里存的就是一个悬垂栈指针。
今天的 `--gc=none` 是**全 arena**,根本不存在这个放置决策,所以没有可判的失败条件 ——
现在写这个用例,写出来的判据只能是「断言一个还不存在的编译错误」,那是占位符,方案禁止。

**建议:** B2 落地后,本用例应与 `nogc_escape_store_map`(维度 3)配对写,
且必须能区分「存 map 后返回」(**编译期**拒绝)与「运行时可见性正确」两件事。

### 2.6 `nogc_alias_append_no_move`:**方案的前提在当前实现里不成立**

方案的风险描述是「`append` 触发搬迁 ⇒ 别名悬空」。实测:**`append` 不搬迁原数组**。

| 探针 | 实测结果 |
|---|---|
| `grown := append(base, 4)` 后 `base` | `[1, 2, 3]`,**len 仍为 3** —— 原数组没动 |
| `alias := base` 在 append 后 | `[1, 2, 3]`,与原对象**恒等**(`alias == base` → `true`) |
| `grown == base` | `false` —— append 返回的是**全新对象** |
| 改 `grown[0]` 后 `base` / `alias` | `[1, 2, 3]` / `[1, 2, 3]` —— 互不影响 |
| 连续 append 10 次,旧别名 | 始终读到**原始对象** `[0]`,内容正确 |
| `p1==p` / `p2==p1` / `p2==p` | 全 `false` —— 每一次 append 都是新对象 |
| append 的拷贝深度 | **浅拷贝**:改 `na[0][0]` 后 `nested[0]` 也变 |
| map 持有数组,append 后不回写 | map 仍是 `[1]`,新数组被丢弃 |

**结论:别名悬空在结构上不可能发生。** `append` 是「拷一份新的、重新绑定」,
不是「原地扩容 + 更新全部引用」。既有记录(`test_valrep.eko`、`test_builder_pattern.eko`
特性 A、`test_astar.eko` 的注释)都写的是「append 返回新数组」,与本次实测一致。

**所以现在写这个用例没有意义**:它会断言「旧别名内容正确」,而这个断言在
「append 原地扩容」的错误实现下**同样会失败** —— 也就是说它确实能测出那个变化,
但今天的实现根本不会变,写出来只是一条永不失败的基线。
**真正的触发日是 `append` 被改成原地扩容的那天**(那时旧别名必须被重新指向,
或者语义必须明确声明「append 后旧别名不再有效」)。建议在 §2 维度 4 表的
`nogc_alias_append_no_move` 行加注「前提:append 改为原地扩容」,避免后人误以为已覆盖。

---

## §3 V3 的更正:**「需要 arena 空闲块复用才有触发条件」这个前提在本实现里不存在**

方案 §6 的 V3 写着:

> `nogc_alias_arena_adjacent` 能否真的撞出边界 bug —— **需要 arena 空闲块复用才有触发条件**;
> 当前 `ArenaAllocator` 的块管理策略未逐行审。

**这条前提经逐行读 + 实测,是错的。** 分两层说明,标注清楚哪些是读代码、哪些是实测。

### 3.1 读代码(`interpreter/core/ArenaAllocator.hpp`,只读未改)

| 事实 | 位置 |
|---|---|
| `alloc` 走碰撞分配:`off = alignUp(used, 16)`,`used = off + want`,**游标单调不回退** | `ArenaAllocator.hpp:197-216` |
| 区间不相交是**构造性保证**:后一次分配的起点 `off' >= used`,而前一次的区间是 `[off, used)` | 同上 |
| **没有 free list**,块一旦挂进链表就不摘(文件头「为什么不用 free list」明写理由) | `ArenaAllocator.hpp:37-43` |
| `free()` 只有**深度 1 的 LIFO 回退**,其余「静默忽略并计数」 | `ArenaAllocator.hpp:218-256`、`:90-112` |
| `collectIfNeeded()` 空实现 —— arena 不回收 | `ArenaAllocator.hpp:262-263` |

### 3.2 实测(`--gc-stats`,`build/baseline/ekoc.exe`)

同一程序(3 万次数组分配):

| 模式 | `bytes_allocated` | `bytes_freed` | `objects_alive` | `collections` |
|---|---|---|---|---|
| `--gc=none` | 10320744 | **0** | 30017 | **0** |
| `--gc=mark-sweep` | 893424 | 9427320 | 2612 | 9 |

**`--gc=none` 下 `bytes_freed` 恒为 0 ⇒ `ArenaAllocator::free()` 在运行时从未被调用**
(对照:mark-sweep 下同一程序 freed 了 942 万字节,说明这条统计本身是活的、不是恒零)。
代码侧也对得上:`deallocateRaw()`(`NoneGC.hpp:248`)是唯一转发给 `arena_.free()` 的出口,
而 sweep 在 none 策略下不存在(`collect()` 是空操作)。

**所以:既没有 free list(代码),也没有 free 调用(实测)。**
V3 说的「空闲块复用」这个触发条件**在当前实现里不存在**。

**顺带确认了 arena 确实在承接对象分配**(否则上面的 `bytes_freed=0` 毫无意义):
10.3MB 的 `bytes_allocated` 与 `slotsFor(8) = 8*2+4 = 20` 槽 × `sizeof(Value)=16`
+ `sizeof(ArrayObject)=24` ⇒ **344 字节/数组**,3 万次 ≈ 10.3MB,量级吻合。

### 3.3 那我改成用什么来压边界

既然触发条件不存在,`nogc_alias_arena_adjacent` 改为**扫偏移 + 扫对齐残数**,
分三段(详见用例内注释):

| 段 | 做什么 | 抓什么 |
|---|---|---|
| phase1 | A、B 各自**整块**填成哨兵,再整块回读 | 区间相交(错位多少都抓到,因为两族哨兵值域不相交) |
| phase2 | **10 万轮**:写 A → 写 B → 回读 A → 回读 B | 「两次写都做完才回读」是刻意的:先写 A 回读 A 再写 B,就永远看不到「B 的写踩了 A」 |
| phase3 | 反复新建**成对**逻辑无关对象 2 万次 | 把相邻分配扫过 bump 游标的不同位置,覆盖多种 16 字节对齐残数 |

**必须如实说明的是:本轮跑完,3 段的 violations 全是 0 —— 未触发任何边界缺陷。**
这与 §3.2 的结论一致(boundary 算错在当前实现里没有观测到),
但「未触发」与「通过」不是一回事:
**本用例现在的价值是「一旦有人把 bump 边界改错,基线会立刻不匹配」,而不是「今天抓到了什么」。**

### 3.4 顺带发现:`ArenaAllocator.hpp:189` 的指针比较确实缺 cast

读 `free()` 的 LIFO 判定 `ptr == dataOf(current_) + last_off_`(`:245`)时,
`ptr` 是 `void*`、`dataOf()` 返回 `uint8_t*`。C++ 里 `void*` 与 `char*`/`uint8_t*`
的 `==` 合法(会转成 `void*` 比较),**当前不构成编译问题**。
但方案 §6 的 V4 把它列为待修 bug。**我没有改动它**(禁令:`interpreter/**` 只读),
仅在此记录:V4 应降级为「风格/可移植性」,不是「会打穿 GC 的正确性 bug」——
`uint8_t*` 就是 `unsigned char*`,`unsigned char*` 与 `void*` 的比较是标准允许的。
若 V4 的真实依据是别的现象,应重新取证再定级。

---

## §4 复现命令

```powershell
$env:EKO_BIN = 'D:\project\litematica-preview\ekolang\build\baseline\ekoc.exe'
(Get-FileHash $env:EKO_BIN -Algorithm SHA256).Hash.ToLower()
# 期望 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79

cd D:\project\litematica-preview\ekolang
python test\run_all_expected.py --only nogc_alias     # 4 passed / 0 failed
python test\run_all_expected.py                       # 87 passed / 0 failed
```

单例双模式逐字节比对(需 cwd = `ekolang`,否则 7 个用 `+=` 的用例会假失败):

```powershell
& $env:EKO_BIN --no-cache --gc=none        test\nogc_alias_arena_adjacent.eko
& $env:EKO_BIN --no-cache --gc=mark-sweep  test\nogc_alias_arena_adjacent.eko
```

测量脚本(`check.py` / `mutate.py`)在 `%LOCALAPPDATA%\Temp\opencode\b4d4\`,
**未进仓库**;临时副本建在同目录并在结束时清理。

---

## §5 需要别的线接手的三件事

1. **`.expected-manifest.json` 要同步。** 防线 2
   (`test/verify_expected_manifest.py`)把「磁盘有 `.expected` 但清单里没有」定为 **P0**,
   本批新增的 4 个 `nogc_alias_*.expected` 目前**未登记**,该检查 exit 2。
   **我没有跑 `--update`**:那会按磁盘重算整份清单,把其它并行线尚未完成的
   `nogc_root_*.expected`(3 个)一并扫进来,产出一份跨越别人文件的巨大 diff,
   且与他们正在做的改动撞车。正确处置是**所有线落地后由清单属主跑一次**
   `python test\verify_expected_manifest.py --update`。
   顺带实测:该检查当前的 `mismatched` 只有 1 项 `nogc_root_constants.expected`,
   **不是本批的**(哈希 `dae249eb4e37` → `82e7c2f9358c`);`no_golden = 42`,本批未推高。

2. **`nogc_alias_append_no_move` 要挂触发条件。** 见 §2.6:它的前提
   「append 原地扩容」当前不成立。建议在方案 §2 维度 4 表该行标注,
   避免后人读成「已覆盖」。

3. **V3 / V4 要按 §3 更正。** V3 的前提在本实现里不存在(§3.1 代码 + §3.2 实测);
   V4 的 `ArenaAllocator.hpp:189` 缺 cast 不足以定为正确性 bug(§3.4)。

---

## §6 本批改动清单

**实现代码改动:0 个文件。**

**新增 8 个文件**(全部在 `test/`,第一天即带 `.expected`):

```
test/nogc_alias_write_through.eko        test/nogc_alias_write_through.expected
test/nogc_alias_two_refs_mutate.eko      test/nogc_alias_two_refs_mutate.expected
test/nogc_alias_arena_adjacent.eko       test/nogc_alias_arena_adjacent.expected
test/nogc_alias_closure_capture_ref.eko  test/nogc_alias_closure_capture_ref.expected
```

**文档新增 1 个**:本文(`doc/b04-d4-alias-findings.md`)。

**未执行任何 git 写操作**(commit / add / stash / reset / checkout / clean 均无)。
`git status --porcelain` 实测:本批的改动只有上述 8 个 `test/` 文件,
其余 `M` / `??` 条目全部来自其它并行线。