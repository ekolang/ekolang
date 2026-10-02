# B04 Y7 验收报告:变异测试 —— 找出所有「假绿」用例

> **性质:独立验收,只读实测。**
> 未修改 `test/` 下任何文件、未修改 `interpreter/**`、未修改任何 `.eko` / `.expected`、
> 未执行任何 git 写操作。唯一新建的仓库文件是本文。
> 所有变异副本、编译产物、探针都在 `%TEMP%\opencode\mut\` 下,`finally` 清理。
>
> 被测二进制:`build\baseline\ekoc.exe`
> 实测 sha256 = `1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79`(与派单给定值一致)

---

## 0. 结论(一句话)

**27 个新 `.expected` 里的 golden 本身是对的(手推值实测全部吻合),但这套测试对 arena 的缺陷几乎完全没有检测力:
我把分配器改坏成「每次分配偏移 8 字节」和「相邻对象重叠 8 字节」两种真实故障后,27 个用例在门禁实际跑的模式(默认 mark-sweep)下
全部 27/27 依旧全绿;就算强行用 `--gc=none` 压 arena,仍有 22/27 全绿 —— 包括 `nogc_alias_arena_adjacent`、
`nogc_oom_align_16`、`nogc_oom_adjacent_no_overlap` 这三个名字直指该故障的用例。**

根因不是「用例写得不好」,而是两条结构性的:

1. **门禁根本没跑 arena。** `ci_check.py` 只调 `run_all_expected.py`,后者不传任何 `--gc*`;
   默认后端是 `mark-sweep`。`run_gc_matrix.py` 存在但没被门禁调用,且自述「骨架阶段只跑 A/C 格」——
   A/C 两格**都是 GC**。所以整套 `nogc_*` 在门禁里贡献的 arena 覆盖是 **0**。
2. **语言层无法观测 arena 边界错误。** 实测布局 `sizeof(Value)=16`、`sizeof(ArrayObject)=24`,
   8 字节的重叠**只落在对象头 `bytes[0,8)`**(`type`、`size` 被清零),
   而 `len()` 读 offset 16、下标访问用固定 offset 24 —— **任何 `.eko` 断言都看不到它**。

---

## 1. 语料盘点(数字全部从目录扫描得出,未写死)

```powershell
Get-ChildItem test -Filter '*.eko' | Where-Object { Test-Path ($_.FullName -replace '\.eko$','.expected') }
```

| 项 | 实测值 | 备注 |
|---|---|---|
| 门禁用例总数 | **103** | `python test\run_all_expected.py` → `==== 103 cases: 103 passed / 0 failed (vm) ====` |
| 其中 `nogc_*` | **27** | |
| **新增(未跟踪)`.expected`** | **27** | `git status --porcelain -- test` 里 `??` 的 `.expected` 计数 |
| `nogc_*` 有源码无 golden(不在门禁内) | **4** | `nogc_lifetime_{escape,nostore_ok,param_ok,scalar_ok}` |

> **与派单数字的出入(必须说清):派单说「33 个新 `.expected`」,实测是 27 个。**
> 方案 §2 汇总表写的是 39 例(阶段 A 26 + 阶段 B 13),实测落地 27 例。
> 我在动手前后各扫了一次,两次都是 103 / 27,期间语料未漂移(`git log` HEAD 一直是 `bf38222`),
> 所以这个出入是**真实的计数差异**,不是测量时机问题。

基线复现(我自己从源码编的对照 exe,未变异):

```
EKO_BIN=...\mut\src_ctrl\ekoc.exe  →  ==== 103 cases: 103 passed / 0 failed (vm) ====
```

**这一步是后面所有结论的前提**:我编出来的 exe 与基线 exe 行为逐字节一致,
所以「变异 exe 的红/绿」只反映变异本身,不反映我的构建环境。

---

## 2. 方法:两个层次的变异

### 2.1 `.eko` 级变异(用例本身)

把 `test/<name>.eko` 复制到 `%TEMP%`,注入单点错误,用基线 exe 跑副本,
stdout 与**仓库里未被触碰的** `.expected` 比对(比法完全复刻 `run_all_expected.py:52-70`,
含 `diff: unordered` 标记处理)。

**每次变异前都跑控制组**(同一临时管线跑未改动的副本),控制组必须 SURVIVED,否则判定管线无效、结果作废。
锚点若出现次数 ≠ 预期,直接判 `ANCHOR-FAIL` —— 静默的空替换会让 SURVIVED 这个结论变得毫无意义。

### 2.2 实现级变异(把被测系统改坏)

这是唯一能回答「这个用例到底抓不抓得住它声称的那个 bug」的方法。
复制 `interpreter/` 到 `%TEMP%`,改源码,单独编一个 exe,与对照 exe 对跑。

| 变异 | 改动 | 模拟的现实故障 |
|---|---|---|
| `align8` | `dataOffset()` 返回 `alignUp(sizeof(Block), kAlign) - 8` | **历史真实 bug**,`ArenaAllocator.hpp:288-297` 逐字记录的那个:所有返回指针 `mod 16 == 8` |
| `overlap16` | `ArenaAllocator::alloc()` 热路径 `current_->used = off + want;` → `= off + want - 16;` | §5 点名的**静默数据损坏**:相邻分配区间相交 8 字节 |

### 2.3 两个变异确实生效(C++ 侧直接测量,不是推断)

探针直接 include 各自源码树里的 `core/ArenaAllocator.hpp` 并实测:

```
################ SOURCE TREE: ctrl ################
alloc# size   ptr%16   (16-byte alignment contract: want 0)
   0    88       0   ok        ...
allocations: 8   misaligned (ptr%16 != 0): 0
200x alloc(88): consecutive OVERLAP count = 0 / 199   worst overlap = 0 bytes

################ SOURCE TREE: align8 ################
   0    88       8   MISALIGNED     (8/8 全部)
allocations: 8   misaligned (ptr%16 != 0): 8
200x alloc(88): consecutive OVERLAP count = 0 / 199   worst overlap = 0 bytes

################ SOURCE TREE: overlap16 ################
   0    88       0   ok
allocations: 8   misaligned (ptr%16 != 0): 0
200x alloc(88): consecutive OVERLAP count = 199 / 199   worst overlap = 8 bytes
```

> **一个必须记录的坑(我自己踩了,浪费了不少时间):**
> `overlap16` 只改在 `alloc()` 的**热路径**;每个块的**第一次**分配走 `allocSlow()`,不受影响。
> 所以「新建 arena + 分配两次」是**测不出重叠的**(实测 `d12=96` 无重叠),
> 必须先分配一个吸收首槽效应的对象,之后同块内的分配才体现偏移(实测 `d23=80`,重叠 8 字节)。
> 我最初的探针因此一度给出与 `200×alloc(88)` 相反的结论,是控制组和交叉编译把它逼出来的。

---

## 3. 【头条】实现级变异结果:27 个用例抓不住分配器故障

### 3.1 在**门禁实际跑的模式**下(不传 `--gc`,即默认 mark-sweep)

```powershell
python impl_mut.py default "DEFAULT MODE (exactly what the gate runs: no --gc flag)"
```

```
case                         control(ctl)   align8       overlap16
nogc_alias_arena_adjacent    GREEN          GREEN        GREEN
nogc_alias_closure_capture_ref GREEN        GREEN        GREEN
nogc_alias_two_refs_mutate   GREEN          GREEN        GREEN
nogc_alias_write_through     GREEN          GREEN        GREEN
nogc_eq_array                GREEN          GREEN        GREEN
nogc_eq_chan                 GREEN          GREEN        GREEN
nogc_eq_closure              GREEN          GREEN        GREEN
nogc_eq_ctrlflow             GREEN          GREEN        GREEN
nogc_eq_map                  GREEN          GREEN        GREEN
nogc_eq_nested               GREEN          GREEN        GREEN
nogc_eq_scalar               GREEN          GREEN        GREEN
nogc_eq_string               GREEN          GREEN        GREEN
nogc_escape_return_array     GREEN          GREEN        GREEN
nogc_mode_oracle             GREEN          GREEN        GREEN
nogc_oom_adjacent_no_overlap GREEN          GREEN        GREEN
nogc_oom_align_16            GREEN          GREEN        GREEN
nogc_oom_alloc_zero          GREEN          GREEN        GREEN
nogc_oom_controlled          GREEN          GREEN        GREEN
nogc_oom_no_free_in_none     GREEN          GREEN        GREEN
nogc_oom_small_block         GREEN          GREEN        GREEN
nogc_root_constants          GREEN          GREEN        GREEN
nogc_root_gc_parity          GREEN          GREEN        GREEN
nogc_root_globals            GREEN          GREEN        GREEN
nogc_root_string_intern      GREEN          GREEN        GREEN
nogc_root_survives_churn     GREEN          GREEN        GREEN
nogc_scope_loop_reuse        GREEN          GREEN        GREEN
nogc_scope_shadow_redeclare  GREEN          GREEN        GREEN

--- survivors (STAY GREEN under a broken allocator) ---
align8    27 / 27
overlap16 27 / 27
```

**实测通过(指实测确认了「抓不住」这个结论):两个被刻意改坏的分配器,门禁一个字都不会报。**

### 3.2 强行压 arena(`--gc=none`)—— 对被测方最宽容的一档

```
case                         control(ctl)   align8       overlap16
nogc_alias_arena_adjacent    GREEN          GREEN        GREEN      <<<
nogc_alias_write_through     GREEN          GREEN        GREEN      <<<
nogc_alias_two_refs_mutate   GREEN          GREEN        GREEN
nogc_alias_closure_capture_ref GREEN        GREEN        GREEN
nogc_eq_array                GREEN          GREEN        COMPILE-ERR
nogc_eq_chan                 GREEN          GREEN        GREEN
nogc_eq_closure              GREEN          GREEN        GREEN
nogc_eq_ctrlflow             GREEN          GREEN        GREEN
nogc_eq_map                  GREEN          GREEN        COMPILE-ERR
nogc_eq_nested               GREEN          GREEN        RED
nogc_eq_scalar               GREEN          GREEN        GREEN
nogc_eq_string               GREEN          GREEN        COMPILE-ERR
nogc_escape_return_array     GREEN          GREEN        GREEN
nogc_mode_oracle             GREEN          GREEN        GREEN
nogc_oom_adjacent_no_overlap GREEN          GREEN        GREEN      <<<
nogc_oom_align_16            GREEN          GREEN        RED
nogc_oom_alloc_zero          GREEN          GREEN        GREEN
nogc_oom_controlled          GREEN          GREEN        GREEN
nogc_oom_no_free_in_none     GREEN          GREEN        GREEN
nogc_oom_small_block         GREEN          GREEN        GREEN
nogc_root_* (5 个)           GREEN          GREEN        GREEN
nogc_scope_loop_reuse        GREEN          GREEN        GREEN      <<<
nogc_scope_shadow_redeclare  GREEN          GREEN        GREEN

--- survivors ---
align8    27 / 27
overlap16 22 / 27
```

被抓住的 5 个,质量也参差:

| 用例 | 表现 | 是否算「真检测」 |
|---|---|---|
| `nogc_eq_nested` | `L5 exp='N1 tag row3' got='N1 tag ?'` | ✅ 真检测,断言抓到了数据损坏 |
| `nogc_oom_align_16` | `L4 exp='spill_bad= 0  str_bad= 0' got='spill_bad= 0  str_bad= 11391'` | ✅ 真检测 |
| `nogc_eq_array` | **rc = -1073741819** | ❌ 段错误(`0xC0000005`),不是断言 |
| `nogc_eq_map` | rc = -1073741819 | ❌ 段错误 |
| `nogc_eq_string` | rc = -1073741819 | ❌ 段错误 |

> 那 3 个「抓住」的其实是**崩了**,不是**发现了**。而且 `nogc_eq_array` 崩之前 stdout 里已经出现
> `[[1, 99], [3, 4], [88, 6]]` 这种可见的静默损坏 —— 它是被崩溃连带逮住的,不是因为它有断言。
> 换句话说:**这 3 个的「检测力」来自运气(内存坏到碰了未映射页),不是来自设计。**

---

## 4. 机制:为什么语言层测不出(实测,非推导)

`core/Object.hpp:115-142` 实测布局:

```
sizeof(Value)=16  sizeof(ArrayObject)=24   total(n) = 24 + 16n
offsetof(ArrayObject, length)=16    offsetof(ArrayObject, elements)=24
```

于是 8 字节的重叠**必然**落在「前一个对象的最后 8 字节 = 后一个对象的头 8 字节」。实测:

```
########## ctrl ##########
q - p = 224 bytes   (allocation = 216)  overlap = -8 bytes
q header [0..7] BEFORE: 01 00 00 00 d8 00 00 00   type=1 size=216
q header [0..7] AFTER : 01 00 00 00 d8 00 00 00   type=1 size=216

########## overlap16 ##########
q - p = 208 bytes   (allocation = 216)  overlap = 8 bytes
q header [0..7] BEFORE: 01 00 00 00 d8 00 00 00   type=1 size=216
q header [0..7] AFTER : 00 00 00 00 00 00 00 00   type=0 size=0     <<< 被整体清零
  len(q)   -> q->length at offset 16 : 12  (UNCHANGED -- len() 看不到)
  q[i]     -> elements[i] at offset 24 : 不受影响(固定偏移)
  q->type  at offset 0                 : *** CLOBBERED ***
  q->size  at offset 4                 : *** CLOBBERED ***
```

**损坏是真的、而且很彻底(`type` 从 ARRAY 变成 0、`size` 从 216 变成 0),但它落在语言够不到的地方:**
`len()` 读 offset 16、下标访问用编译期固定的 offset 24,
而语言里没有指针类型、没有地址运算符、没有 `alloc` 内建(`nogc_oom_align_16:21-22` 与
`nogc_oom_adjacent_no_overlap:14-16` 都**自己承认了**这一点)。

⇒ **这不是「用例写得不够狠」,是这一整类故障在 `.eko` 层结构性不可观测。**
再好的 `.eko` 用例也测不到它;要测必须有 C++ 侧探针 —— 这正是 `nogc_oom_align_16:46`
自己写的那句「本用例**不能**替代对齐的逐字验证(那需要 C++ 侧探针,见 findings §5)」。
**用例作者知道这个局限并写下来了;问题在于文件名和门禁里的绿色让人以为它被覆盖了。**

---

## 5. 门禁为什么碰不到 arena(完整因果链,逐条实测)

| 环节 | 实测 |
|---|---|
| `ci_check.py` 调用谁 | 只调 `run_all_expected.py`(全仓 grep `gc_matrix` 只命中 `run_gc_matrix.py:346` 自己的临时目录前缀,和 `classify_gc_declaration.py:481` 的一句注释) |
| `run_all_expected.py` 传不传 `--gc*` | 不传。`args = [EKO]` + 可选 native + `--no-cache` + 路径 |
| 默认后端是什么 | **mark-sweep**(`GcOptions.hpp:9` 「mark-sweep(默认)」;`:67` `return "mark-sweep";`) |
| 实测默认模式后端 | `nogc_alias_arena_adjacent --gc-stats` → `objects_alive: 447  collections: 13` |
| `run_gc_matrix.py` 被门禁调了吗 | **没有** |
| 它覆盖哪几格 | `--list` 输出:`A 格 已声明+--gc=mark-sweep → GC  74` / `C 格 不声明+--gc=mark-sweep → GC  103`,并自述「**未实测 B/D 格**」 |

**A 格和 C 格都是 `mark-sweep`。D 格(`--gc=none`,唯一会走 arena 的那一格)没有实现。**

⇒ 即使有人明天把 `run_gc_matrix.py` 接进 `ci_check.py`,arena 仍然不会被跑到。

---

## 6. `nogc_mode_oracle`:门禁的前提无人守护(实测出悬崖位置)

方案 §4.2 把模式断言全押在这个用例的「分配量足够大」上。实测 `churn(n)` 对 `collections` 的影响:

```
n        | --gc=mark-sweep              | --gc=none
1        | collections=0 alive=5        | collections=0 alive=5
10       | collections=0 alive=14       | collections=0 alive=14
100      | collections=0 alive=104      | collections=0 alive=104
500      | collections=0 alive=504      | collections=0 alive=504
1000     | collections=0 alive=1004     | collections=0 alive=1004
2000     | collections=0 alive=2004     | collections=0 alive=2004     <<< 仍不可区分
5000     | collections=1 alive=2436     | collections=0 alive=5004     <<< 悬崖在这
10000    | collections=3 alive=2300     | collections=0 alive=10004
30000    | collections=11 alive=1756    | collections=0 alive=30004
```

**悬崖在 2000 与 5000 之间。`churn(30000)` 改成 `churn(1)`,`.expected` 逐字节不变(实测 SURVIVED)。**

派单怀疑的正是这个:「它依赖分配量足够大这个前提,而这个前提没有任何测试在守护」。
**实测确认:全仓没有任何测试会因为这个数字被改小而变红。**
该用例的头部注释(第 55-56 行)把 `n=30000` 写成「实测下界」,但那只是注释,不是断言。

---

## 7. `.eko` 级变异:逐个结论

格式:用例名 / 注入了什么变异 / 期望是否抓到 / 实测是否抓到 / 判定

| # | 用例 | 注入的变异 | 期望 | 实测 | 判定 |
|---|---|---|---|---|---|
| A1 | `nogc_alias_arena_adjacent` | phase3 `while (c < 20000)` → `< 1` | 存活(只打印 violation 计数) | **SURVIVED** | **假绿**:20000 轮压力对 golden 零贡献 |
| A2 | 同上 | phase3 → `< 0`(整段删掉) | 存活 | **SURVIVED** | **假绿**:phase3 可整段删除而无人察觉 |
| A3 | 同上 | phase2 `while (i < 100000)` → `< 8` | 抓到 | CAUGHT | 抓到,但**靠最终 A/B 的值**,不靠 violation 计数 |
| A4 | 同上 | B 的哨兵族 `8000000` → `2000000`(写侧) | ? | ANCHOR-FAIL | 锚点缩进不匹配,未执行 |
| A4b | 同上 | B 的校验 `8000000` → `2000000`(读侧) | ? | CAUGHT | 抓到(`violations = 8`)。**但单独改读侧就红,说明只改写侧(A4)很可能抓不到 —— 未补测** |
| A5 | 同上 | phase2 改成「读完 A 再写 B」 | 存活 | **SURVIVED** | **假绿**:头部 `:24-25` 宣称「两次写都做完才回读」是**本用例的关键**,但这个顺序 golden 一点都不钉 |
| S1 | `nogc_scope_loop_reuse` | `run(100000)` → `run(1)` | 抓到 | CAUGHT | 抓到,但靠 `checksum`(线性于 n)的**数值**,与内存压力无关 |
| S2 | 同上 | 删掉 `print("canary", canary)` | 抓到 | CAUGHT | 抓到 |
| S3 | 同上 | canary 末位 `88` → `99` | 抓到 | CAUGHT | 抓到。**但这恰恰说明 canary 只是被当成常量钉住,没有任何动态校验** |
| S4 | 同上 | 在循环内加 `if (canary[7] != 88) { checksum += 1e9 }` | 若 canary 真被踩则抓到 | **SURVIVED** | **假绿**:头部 `:14-16` 说「canary 才是本用例真正的断言」,实测 100000 轮里 canary **一次都没被踩过**,该断言完全惰性 |
| S5 | 同上 | 删 `m["last"] = buf[7]` | 抓到 | CAUGHT | 抓到(`len(m)` 2→1) |
| M1 | `nogc_mode_oracle` | `churn(30000)` → `churn(1)` | 存活 | **SURVIVED** | **假绿(且是设计使然)**:stdout 与分配量无关 ⇒ golden **结构上**无法守护 §6 的前提 |
| M2 | 同上 | → `churn(0)` | ? | CAUGHT | 抓到(返回初值 `[0]`,`last[9]` 越界 → `nil`) |
| C1 | `nogc_eq_chan` | 破坏 FIFO:`10,20,30` → `30,20,10` | 抓到 | CAUGHT | 抓到。**证明 `diff: unordered` 只瞎顺序,不瞎内容** |
| C2 | 同上 | 删掉 `close(c4)` | ? | **SURVIVED** | **假绿**:头部 `:86` 宣称「本用例最关键的一条」是 close 后仍能取完缓冲值 —— 删掉 `close` 输出**一模一样**,这个用例根本没验 close 语义 |
| C3 | 同上 | `produce(c5, 4)` → `produce(c5, 3)` | 抓到 | CAUGHT | 抓到,但表现为**输出从 H5 起全部截断**(撞缺陷 C 的静默终止) |
| C4 | 同上 | `c4 <- 8` → `c4 <- 88` | 抓到 | CAUGHT | 抓到 |
| C5 | 同上 | 打印里的字面量 `expect 30` → `expect 31` | 抓到 | CAUGHT | 抓到。**说明 golden 钉的是字符串字面量,不是计算出的断言** |
| C6 | 同上 | 仅在行尾加注释 | — | SURVIVED | **控制组**(证明注释不影响输出),不计 |
| C6b | 同上 | H1 / H2 两个 print 块对调 | 存活 | **SURVIVED** | **预期内的已知代价**:`diff: unordered` ⇒ **任何行序变动都不可见** |
| L1 | `nogc_oom_align_16` | `KMAX 48 → 3` | 抓到 | CAUGHT | 抓到,但靠打印出的 `kmax=` 字面量 |
| L2 | 同上 | `ROUNDS 300 → 1` | 抓到 | CAUGHT | 同上,靠 `rounds=` 字面量 |
| L3 | 同上 | 删掉中间槽检查(`a[1] != 0` → spill_bad) | 存活 | **SURVIVED** | **假绿**:这是全文件**唯一**能发现「块被部分写坏」的检查,删掉零影响 |
| L4 | 同上 | 删掉全部字符串检查 | 存活 | **SURVIVED** | **假绿**:头部 `:34-37` 已自承字符串探测弱,实测弱到**完全没有探测力** |
| L5 | 同上 | 加一个未被使用的变量 | — | SURVIVED | **控制组**,不计 |

**小计(剔除 2 个控制组):23 个有效变异,抓到 13,存活 10 ⇒ 存活率 43%。**

---

## 8. 一个正面结论:golden 本身确实是手推且正确的

派单引用的威胁是「`gen_expected.py` 先写 `.expected` 再检查 rc,能把错误行为固化成基线」。
我把两个**头部明确声称是手推**的 golden 独立重算了一遍:

```
nogc_scope_loop_reuse
   header formula 2*(0+..+99999) + 10*100000 = 10000900000
   golden line                       : ['checksum 10000900000']
   -> MATCHES hand derivation

nogc_alias_arena_adjacent
   derived A = [1099992, ..., 1099999]
   golden  A = A = [1099992, ..., 1099999]
   -> A MATCHES
   derived B = [9099997, 9099998, 9099999, 9099992, ..., 9099996]
   golden  B = B = [9099997, 9099998, 9099999, 9099992, ..., 9099996]
   -> B MATCHES
```

**实测通过:这两个用例的期望值确实是手算的,不是从 VM 输出抓的,推法也对。**
(注意 `B` 的「转过一位」的形状也吻合 —— 那是写落对了位置的旁证。)

**但这只覆盖 2 个用例**,而且 §7 的 S4/L3/C2 表明:**golden 正确 ≠ 用例有检测力。**
本节结论应当这样读:「§4.3 威胁对这 2 个用例**不成立**」,不能推广成「33/27 个 golden 都是对的」。

---

## 9. `nogc_eq_chan` 负载抖动(实测 3/40)

它自己的头部(`:169-176`)记录过「2/10 的运行会丢行」,并把并发段压到 1 个协程来规避。
实测:

| 条件 | 结果 |
|---|---|
| 空载 20 次 | 2 次与 golden 不符 |
| 空载 40 次 | **40/40 全部相符** |
| **加 6 个满载 CPU 作业,40 次** | **3 次不符**,内容固定为:<br>MISSING `- H8-recv-4242`<br>EXTRA `+ H8-recv-nil` |

`H8-recv-nil` = 协程从无缓冲 channel `c0` 收到 `nil`,即主协程 `c10 <- 4242` 的交接没生效。
**这是 VM 的真实并发缺陷,而且这个用例确实抓到了它**(不是假绿)。
但它让门禁**非确定**:约 7.5% 的运行会因为与本次改动无关的原因变红。
长期看这会训练人忽略红色,属于另一种形式的危害。

---

## 10. 没验 / 只做了分析的部分

诚实划界:

| 项 | 状态 |
|---|---|
| `.eko` 级变异 | **只对派单点名的 5 个用例做了手工设计变异(23 个有效变异)** |
| 全 27 个用例的通用变异扫描(统一「翻转一个 `+`」) | **没验完 —— 判为 inconclusive,不算结论。** 第一版 25s 超时导致 20/27 落到 TIMEOUT;改成 FLIP-only 后脚本在打印行索引上崩了(`IndexError`)。修好再跑即可,方法本身已就绪(`sweep.py` / `sweep_flip.py`) |
| native 后端 | 没测。派单也没要求 |
| 4 个 `nogc_lifetime_*`(有源码无 golden) | 没测。它们本就不在门禁内,连 baseline 都不存在,无从变异 |
| 阶段 B 用例 | 不存在(方案 §5:必须等 B2 逃逸分析),无从测 |
| §3.3 的「B 格:声明了 GC 的程序 `--gc=none` 仍跑 GC」 | 本次没单独验(与本线任务无关) |
| 变异体只覆盖 arena 分配器 | 是。`align8` / `overlap16` 只动 `ArenaAllocator.hpp`,**没有**试逃逸分析、GC 标记、map 桶等其它失效模式 |

---

## 11. 建议(按性价比排序)

1. **把 D 格(`--gc=none`)接进门禁。** 现状 arena 覆盖为 0,这是所有其它结论的前提。
   需要动的是 `run_gc_matrix.py`(补 D 格)+ `ci_check.py`(真的去调它)。
   在此之前,任何 `nogc_*` 变绿都不代表 arena 没坏。
2. **给 arena 缺陷加一个 C++ 侧探针用例,别指望 `.eko`。** §4 已证明这类损坏结构性不可观测。
   形态可以很轻:一个 `build/` 下的独立 `.cpp`,include `core/ArenaAllocator.hpp`,断言
   「连续 alloc 的指针两两不相交」「每个指针 `% 16 == 0`」。这两个断言我已经在本轮实测中验证过
   能分别抓住 `overlap16` 和 `align8`(`199/199` 与 `8/8`)。
3. **`nogc_oom_align_16` 改名。** 它不测对齐(自己 `:20-22`、`:46` 都承认),
   测的是「没有跨对象串扰」。名字会让读的人以为对齐已被钉住 —— 这正是本次能一路绿灯的原因。
4. **给 `nogc_mode_oracle` 的 `n=30000` 加断言。** 最低成本:让探针把自己的
   `collections` 打进 stdout 并写进 `.expected`(§6 实测悬崖在 2000~5000,当前值有约 6 倍余量,
   但**没有任何东西守着它**)。
5. **补 `nogc_eq_chan` 的 close 语义**(§7 C2:SURVIVED)与
   `nogc_oom_align_16` 的中间槽检查(§7 L3:SURVIVED)—— 这两处是删掉断言零成本的,说明它们本来就没在工作。
6. **`nogc_eq_chan` 的并发抖动要么修 VM,要么把该段标成非门禁项。**
   7.5% 的假红会稀释门禁的可信度。

---

## 12. 复现方式

```powershell
$env:EKO_BIN = 'D:\project\litematica-preview\ekolang\build\baseline\ekoc.exe'
Set-Location 'D:\project\litematica-preview\ekolang'
# 本轮全部脚本在 %TEMP%\opencode\mut\ 下,已清理;重建需要:
#   1) Copy-Item -Recurse interpreter  -> mut\src_ctrl / src_align8 / src_overlap16
#   2) 对后两者按 §2.2 改 ArenaAllocator.hpp
#   3) g++ -std=c++17 -O2 -I<tree> -DEKO_VERSION_MAJOR=0 -DEKO_VERSION_MINOR=1 \
#        -DEKO_VERSION_PATCH=0 -o <tree>\ekoc.exe <tree>\main.cpp <tree>\console\console.cpp -lws2_32
#      （裸 g++ 需先 $env:PATH = "C:\Environment\cpp\mingw64\bin;$env:PATH"；
#        编好后把基线的 libstdc++-6.dll / libgcc_s_seh-1.dll / libwinpthread-1.dll 复制到同目录）
#   4) python mut\mutate.py <plan.json>      # .eko 级变异
#      python mut\impl_mut.py default|none   # 实现级变异
#      python mut\probe6.cpp -> arena 布局与重叠落点实测
#      python mut\probe_oracle.py            # mode_oracle 悬崖扫描
#      python mut\audit.py                   # 手推 golden 审计 + chan 抖动
```

**未执行任何 git 写操作。** `git log -1` 全程为 `bf38222`。
`test/` 下 4 个 `M` 状态文件(`gen_expected.py` / `mkexpected.py` / `verify_errmsg.py` /
`verify_escape_summary.py`)在我开工前就已是 modified,非本次改动。
