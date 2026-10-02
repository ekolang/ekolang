# B04 验收 Y2 —— 新 `.expected` 真实性审计

> **性质:只读验收。未修改 `test/` 下任何文件、未改 `interpreter/**` / `tools/**`、
> 未动任何 `.eko` / `.expected`,未执行任何 git 写操作。**
> **基线 exe:** `build\baseline\ekoc.exe`
> sha256 `1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79`
> (跑前跑后一致,与派单给定值相同)
> 临时脚本与临时副本在 `%TEMP%\opencode\`,`finally`/末尾已清理,未进仓库。

---

## 0. 结论(一句话)

**33 个新 `.expected` 这个数字不成立 —— 目录扫描只有 27 个;这 27 个从内容上确实是
「按推导手写且判断正确」的(8 个重点用例我全部先独立推导再对账,8/8 一致),
但它们当中至少有 3 个把「派单要求的判据」换成了更弱的代理并自行在注释里承认,
而「无 GC 覆盖」在已交付门禁里实为 0 —— 27 个 nogc 用例在所有 runner 里都跑在
mark-sweep 上,arena 从未被门禁执行过。**

拆成三句:

| 判定 | 范围 | 结论 |
|---|---|---|
| golden 内容正确性 | 抽审 8 例(优先表全 8)+ 全量 27 例机器比对 | **一致**,无一例把错误行为固化成基线 |
| golden 判据是否等于派单要求 | 8 例逐条对方案 §2 | **3 例不一致**(oom_controlled / oom_align_16 / mode_oracle),均为**自觉**降级并写在 .eko 注释里 |
| 「无 GC 套件」的实际门禁价值 | 全量 | **不成立**:门禁只跑 GC 后端,F1 |

---

## 1. 审计方法与纪律

### 1.1 顺序(按派单要求)

对抽中的 8 个用例,严格按 **读 `.eko` → 自己推导 → 才开 `.expected`** 执行。
推导结论在打开任何目标 golden 之前写死在
`%TEMP%\opencode\y2-derivation-sealed.md`,可复核。

### 1.2 披露:一次非故意的 golden 内容泄漏

我在查「nil 的打印格式」时对 `test/*.expected` 做了全库 grep,
这一次 grep **顺带命中了两个目标 golden 的内容**:

```
test\nogc_eq_string.expected:25:            越界读: nil nil nil
test\nogc_root_survives_churn.expected:17:  post_missing nil
```

影响评估(如实说明):

- 这 2 行**都在我的推导之内**,且推导结论与之一致
  (`post_missing nil` 我独立推出是第 17 行 `nil`;
  `s[5]/s[99]/s[0-1]` 越界读我原本标为「未知」)
- 只有 `越界读` 这一项从「独立判定」降级为「不可独立判定」
- 其余 76 行结论不受影响
- 泄漏发生在我写 sealed 推导**之前**,方向是「先看到答案再确认」而非「先定答案再核对」,
  故不构成「照着答案编推导」

除此之外,8 个目标 golden 在 sealed 推导写定之前**一次都没有被打开过**。

### 1.3 环境事实(先说清,避免读者复现踩坑)

- `run_all_expected.py` 的真实调用是 `args = [EKO, "--no-cache", path]`
  (`test/run_all_expected.py:95`),**不传任何 `--gc*`**,且要求 `rc == 0`(`:175`)
- `interpreter\ekoc.exe` 与 `build\baseline\ekoc.exe` 是**同一个二进制**
  (sha256 都是 `1992e8cc...`),差别只在 `interpreter\` 目录下**没有 MinGW DLL**
  (`interpreter dll count = 0`),所以从那个目录启动会 `0xC0000135`

---

## 2. 数字:全部来自目录扫描

```
PS> Get-ChildItem test -Filter 'nogc_*.expected' | Measure-Object | % Count
27
PS> Get-ChildItem test -Filter 'nogc_*.eko'       | Measure-Object | % Count
31
PS> Get-ChildItem test -Filter '*.expected'       | Measure-Object | % Count
103
```

| 项 | 扫描值 | 与派单/方案对照 |
|---|---|---|
| 新 `.expected` | **27** | 派单说 33 → **不成立** |
| `nogc_*.eko` | 31 | 其中 4 个是既有 `nogc_lifetime_*`,**仍无 golden**(§0.2 反面教材未清) |
| `test/*.expected` 总数 | 103 | 方案 §0.1 写 76 → 又是移动靶 |

> **「27 / 31 / 103」才是地面真相,且再次印证方案 §0.1 的教训:
> 任何写死用例数的门禁都是移动靶。**

---

## 3. 全量机器比对:27/27 golden 与实际行为逐字节一致

`%TEMP%\opencode\y2_all.py`(跑法与门禁一致:`[EKO, --no-cache, path]`,cwd=`ekolang`):

```
scanned nogc_*.expected count = 27
exe sha256 = 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79

name                                  rc  bytes lines match none==gs  coll  alive
--------------------------------------------------------------------------------
nogc_alias_arena_adjacent              0    377     7  True     True    13    447
nogc_alias_closure_capture_ref         0    426    12  True     True     0     26
nogc_alias_two_refs_mutate             0    554    15  True     True     0     17
nogc_alias_write_through               0    238     8  True     True     0     18
nogc_eq_array                          0   1440    56  True     True     6   3167
nogc_eq_chan                           0    267    18  True     True   194   6060
nogc_eq_closure                        0    318    22  True     True   193   6052
nogc_eq_ctrlflow                       0    396    18  True     True     0     95
nogc_eq_map                            0   1831    55  True     True     6   2803
nogc_eq_nested                         0    295    20  True     True   194   6110
nogc_eq_scalar                         0    901    44  True     True     6   6670
nogc_eq_string                         0    973    46  True     True     4  22095
nogc_escape_return_array               0    210    17  True     True     0    226
nogc_mode_oracle                       0     30     2  True     True    11   1756
nogc_oom_adjacent_no_overlap           0    105     5  True     True    19  31145
nogc_oom_align_16                      0    119     5  True     True   267   2944
nogc_oom_alloc_zero                     0    127     5  True     True    12   3423
nogc_oom_controlled                    0     94     5  True     True     5  60017
nogc_oom_no_free_in_none               0    125     5  True     True   100   1727
nogc_oom_small_block                   0    139     6  True     True    70  34339
nogc_root_constants                    0    142    11  True     True     7   2045
nogc_root_gc_parity                    0    196     9  True     True     7   2076
nogc_root_globals                      0     66     4  True     True     0     15
nogc_root_string_intern                0    162    11  True     True     7   2055
nogc_root_survives_churn               0    320    18  True     True     7   2093
nogc_scope_loop_reuse                  0     61     2  True     True    48   3589
nogc_scope_shadow_redeclare            0    164    10  True     True     0     17

MISMATCH golden-vs-run: none
```

三个可直接读的结论:

1. **`match` 全 True / `rc` 全 0** —— 27 个 golden 没有一个与当前行为不符。
   §4.3 威胁里最坏的那种情况(**golden 记着错误行为、程序其实是坏的**)**没有发生**。
2. **`none==gs` 全 True** —— 27 个用例在 `--gc=none` 与 `--gc=mark-sweep` 下
   stdout **逐字节相同**。这正是方案 §2 维度 1 的地基,成立。
   但它同时说明:**这 27 个 golden 本身没有任何后端区分度**(见 F2)。
3. `coll` 列是**默认后端**(不传 `--gc`)的 `collections`。
   `nogc_mode_oracle` 默认 `collections=11`,与显式 `--gc=mark-sweep` 相同 ⇒
   **默认后端是 GC,不是 arena**(见 F1)。

---

## 4. 重点 8 例逐个结论

每例给:实测 / 独立推导 / 判定。
「活性」= 我在 `%TEMP%` 的**副本**上注入故障,看 golden 是否变红(证明断言不是恒真)。
副本用完即删,`test/` 未被触碰。

---

### 4.1 `nogc_alias_write_through` —— 判定:**一致**(派单第 1 优先)

**实测**(rc=0,238 字节,8 行):
```
before      q[3] = 40
after p[3]=4   q[3] = 4
after q[0]=111 p[0] = 111
identity p == q -> true
q as a whole = [111, 20, 30, 4, 50]
map alias: m[v] after n[v]=99 -> 99
map identity m == n -> true
control: fresh r[3] = 40  r == q -> false
```

**独立推导**(开 golden 前写定):
```
before      q[3] = 40            p 未写时 q[3]=40
after p[3]=4   q[3] = 4          核心:别名写可见
after q[0]=111 p[0] = 111        反向也可见
identity p == q -> true
q as a whole = [111, 20, 30, 4, 50]
map alias: m[v] after n[v]=99 -> 99
map identity m == n -> true
control: fresh r[3] = 40  r == q -> false
```

**判定:一致。** 派单问「golden 里真有 `q[3] == 4` 这个断言吗」——
**有,而且是第 2 行**,并且双向(`p→q`、`q→p`)都覆盖了。

**活性实测**(锚定到代码行,`assert src.count(old)==1` 保证只改代码不改注释):

| 注入 | golden 仍绿? |
|---|---|
| `p[3] = 4` → `p[3] = 40`(写成空操作) | no (live) |
| `q[0] = 111` → `q[0] = 1` | no (live) |
| `q := p` → `q := [10,20,30,40,50]`(改成值语义) | no (live) |
| `n := m` → `n := {"v": 1}`(破坏 map 别名) | no (live) |
| `r := [10,20,30,40,50]` → `r := p`(拆掉负向对照) | no (live) |

**这条用例是 27 个里质量最高的一个**:核心断言在、反向断言在、负向对照在,
且 5 个注入全部被抓住。.eko 头部还专门解释了「为什么必须有负向对照」
(区分「别名可见」与「所有数组共享一份存储」两种错误)——这个论证是对的。

---

### 4.2 `nogc_oom_controlled` —— 判定:**golden 一致,但与派单要求不一致**

**实测**(rc=0,94 字节,5 行):
```
depth= 60000
walked= 60000
stamp_bad= 0  shape_bad= 0
stamp_sum= 1799970000
OOM_CONTROLLED_OK
```

**独立推导**:
- 建 60000 层链,层 k 的第 5 槽写创建序号 i,链头是 i=59999
- 走链时 `cur[5]` 应依次为 `59999, 59998, …, 0`
- `stamp_sum = Σ_{s=0..59999}(59999-s) = 59999×60000/2 = ` **`1799970000`**
- 走完 60000 步落在初始 `[]`,`len==0` ⇒ `shape_bad` 不增
- 全部 `bad` 计数器应为 0

**判定:golden 内容与我的推导完全一致**(含 1799970000 这个可独立复算的数)。
**但派单问的第二个问题,答案是「不是受控 OOM,golden 里根本没有 OOM 断言」。**

`test/nogc_oom_controlled.eko:19-36` 自己写明了原因(不是隐瞒):

```
//   ✗ 不能断言 OOM:一旦真的 OOM,rc != 0,run_all_expected.py:175 判 FAIL。
//   ✗ 不能在 .eko 里 catch OutOfMemoryError:语言**没有 try/catch**
//   ✓ 能断言:24MB 量级的不可回收链在**两种模式下都完整无损**
```

**受控 OOM 的能力实测是存在的**,只是没被任何 golden 钉住:

```
PS> ekoc --no-cache --gc=none --max-heap 8388608 test/nogc_oom_controlled.eko
rc=1
ekoc.exe : 错误 [0:0]: RE_RUNTIME: OutOfMemory: requested 408 bytes but heap limit reached after GC
```

⇒ 派单 §2 维度 5 第 1 行「断言是 `OutOfMemoryError` 且 rc 明确」
**在 `.expected` 这个载体里无法实现**(runner 硬编码要求 `rc==0`)。
方案 §2 写的「现状 `gc_oom.eko` 是 `0xC00000FD`(栈溢出)⇒ 不满足」这条,
在本用例上**已被实测推翻**:是受控 OOM,不是栈溢出。

**判定:一致(就其实际测内容而言)/ 不一致(就方案 §2 dim5-row1 的要求而言)。**
→ 记为 **F4**。要点:golden 内容没错,但末行 token 叫 `OOM_CONTROLLED_OK`
而它一个 OOM 都没断言,这个**标签是误导性的**。

---

### 4.3 `nogc_mode_oracle` —— 判定:**一致,但判据真空**(派单第 3 优先)

**实测**(rc=0,**30 字节**,2 行):
```
oracle_last 10 1 10
ORACLE_OK
```

**独立推导**:`churn(30000)` 每轮造 `[1..10]` 赋给 `keep`,返回最后一次 ⇒
`last=[1..10]`,`len=10`,`last[0]=1`,`last[9]=10`。
字节数推导 = `"oracle_last 10 1 10\n"`(20+1) + `"ORACLE_OK\n"`(10) = **30**,
与磁盘实测 30 **完全吻合**。

**判定:一致。** 派单的疑问「30 字节到底断言了什么、是不是根本没断言」——
**答案:它断言的确实只有两个与分配量无关的常量,而且是刻意的。**
`test/nogc_mode_oracle.eko:59` 写明「只打印与分配量无关的常量」。

**活性实测 —— 这是真空的直接证据:**
`churn(30000)` → `churn(1)`(分配量降到 1/30000)后 **golden 仍然全绿**。
(对照组:`churn(0)` 会变红,因为 `len(last)` 变 0 —— 说明它只钉「最后一个数组」,
完全不钉「攒了多少」。)

**但探针本身是有区分度的**,实测:

```
mode=<none>            collections=11  objects_alive=1756   bytes_freed=11525184  rc=0
mode=--gc=none         collections=0   objects_alive=30004  bytes_freed=0        rc=0
mode=--gc=mark-sweep   collections=11  objects_alive=1756   bytes_freed=11525184  rc=0
```

即 11/1756 vs 0/30004,`collections` 判据完全可用。

**问题在于没人消费它。** `test/run_gc_matrix.py` 有
`parse_mode_assertion()` 与 `CELL_SPECS[*]["needs_mode"]` 接口,但跑起来输出:

```
==== 103 cases: 103 passed / 0 failed (A/C) ====
     未实现: B/D 格（需 §4.2 探针 nogc_mode_oracle 提供真值；解析接口 parse_mode_assertion 已就位）
```

⇒ **模式断言是骨架,不是实现。** → 记为 **F2**。

---

### 4.4 `nogc_root_survives_churn` —— 判定:**一致**,顺序正确

**派单问:顺序对不对?** —— **对。** 源码三段式,实测确认:

- 段 1(`:32-58`):建 5 个根(r_arr / r_map / r_deep / r_str / `build_from_call()` 返回值)+ 立刻读一次基线
- 段 2(`:60-75`):`var junk = churn(20000)`
- 段 3(`:77-107`):末尾逐字段校验全部 5 个根 + `post_missing nil` 反例对照

**独立推导**(节选,全部 18 行均先写定):
```
pre_str_len 19            "survives-churn-root" = 8+1+5+1+4 = 19
post_arr_whole [1, 2, 3, 4, 5, 6, 7, 8]
post_deep 100 200 300     三层引用链末端
post_str_eq true
post_missing nil          map 未命中
```

**判定:18 行逐行一致。** 顺序正确 ⇒ 这个用例**能**测到 §2 dim6-row4 说的
「根对象被 bump 覆盖」。反例对照(`post_missing nil`)同时挡住
「读到垃圾」与「读不到」两种损坏,设计到位。

**活性实测:**
| 注入 | golden 仍绿? |
|---|---|
| 交换顺序(在 `var junk = churn(20000)` 处插标记) | no (live) |
| 压力后破坏根 `r_arr[0] = 999` | no (live) |
| **`churn(20000)` → `churn(10)`(压力降 2000 倍)** | **YES(真空)** |

最后一条是**真实弱点**(不是我的坏探针):**golden 与压力大小完全无关**。
把分配量砍掉 99.95%,输出一个字都不变。含义:这个用例只能抓到
「churn 真的发生了并且真的踩到了根」,抓不到「churn 强度不够、根本没踩」。
→ 记为 **F6**(低危:它仍是有效的回归基线,但「压力足够」这个前提无人断言)。

---

### 4.5 `nogc_eq_string` —— 判定:**一致**(派单问的四类操作全覆盖)

**派单问:拼接/比较/索引/`len` 四类都覆盖了吗?** —— **全覆盖,且各不止一处。**

| 操作类 | 源码小节 | golden 中的实据 |
|---|---|---|
| 拼接 | 4.1 / 4.2 / 4.8 | `foobar` / `foo-bar` / `xyz` / `空串参与拼接: [] 0` / `n=42` `f=1.5` `t=true` / `churn 长度和 268890` |
| 比较 | 4.3 | `true false true` / `算出来的串 == 字面量: true true` / `按值比,不按地址比: false` / `与数字串比: true true` / `空串: true false` |
| 索引 | 4.4 / 4.5 | `h e o` / `越界读: nil nil nil` / `el he lo hello 2` / `越界夹紧: hello ` |
| `len` | 4.4 | `5` / `len("中文abc") = 9`(UTF-8 字节数)/ `最后一个字节: o` |

**我独立复算的两个关键数(先写定后对账):**

- `len("中文abc")` = 3+3+3 = **9** ⇒ golden 是 9 ✓(证明 `len` 是字节数不是字符数)
- churn 长度和:`len("k"+t+":") = 2 + 位数(t)`,t=0..39999
  `= 2×40000 + [10×1 + 90×2 + 900×3 + 9000×4 + 30000×5]`
  `= 80000 + 188890` = **`268890`** ⇒ golden 是 `churn 长度和 268890` ✓

**活性实测:**`t < 40000` → `t < 20000`(变红)、`len("中文abc")` → `len("中文abcd")`(变红)。

**额外加分项(值得单独点名):** 这个用例**主动放弃了字符串大小比较**,
并在 `:28-43` 写明理由——实测 `<` `>` 对字符串恒为 false、`<=` `>=` 恒为 true
(根因 `VMOptimized.hpp:1083-1090 op_gt` 走 `toFloat`,非数值一律 0.0),
并明确写下:

```
//     · 写进 .expected 等于把一个 bug 固化成基线，日后有人修好排序
//       本用例反而变红 —— 那是「假红」
```

**这正是本次审计要考的分寸,而这一份做到了。** 对比之下
`nogc_scope_shadow_redeclare` 固化了另一个缺陷(见 F7)——虽然它也标注了。

---

### 4.6 `nogc_scope_loop_reuse` —— 判定:**一致**,1e5 已确认

**派单问:源码里真的是 1e5 吗?** —— **是。** `test/nogc_scope_loop_reuse.eko:51`:
```
run(100000)
```

**独立推导**(先写定):
- 每轮 `checksum += buf[0] + m["i"] + len(buf) + len(m) = i + i + 8 + 2 = 2i + 10`
- `Σ_{i=0..99999} (2i+10) = 2×(99999×100000/2) + 10×100000`
  `= 9999900000 + 1000000` = **`10000900000`**

**实测:**
```
checksum 10000900000
canary [11, 22, 33, 44, 55, 66, 77, 88]
```

**判定:一致。** 两行都对,checksum 精确等于我手算的 10000900000。

**顺带排除一个真实风险:** `10000900000 > 2^32`,若 int 是 32 位会溢出成负数。
实测输出是正的 10000900000 ⇒ **ekolang 的 int 是 64 位**(同 `nogc_eq_scalar`
里的 `4611686018427387904` = 2^62 也印证)。**不是侥幸,是真的没溢出。**

**活性实测(3/3 全活):**`len(m)` → `len(m)+1`(变红)、
canary 首元素 `11` → `111`(变红)、循环体 `buf[0] = i` → `i+1`(变红)。

**一点必须说清的定位问题:** 该用例针对的风险是
「循环体内分配不逃逸 → 复用同一块」被违反(阶段 B / B2 逃逸分析落地后的路径)。
**今天两种后端都不复用循环内的块**(arena 每次新 bump;GC 在堆上),
所以这条风险**今天无法被触发**。它现在是**回归基线**,不是**当前能抓 bug 的探针**。
这不是缺陷,但也不该被算成「已抓到 bug」。

---

### 4.7 `nogc_escape_return_array` —— 判定:**一致**,返回后确实被用了

**派单问:返回后真的用了那个数组吗?还是被优化掉了?** —— **真用了,而且用了两轮。**

**实测**(rc=0,17 行):
```
len 6 6
0 3 100 / 1 4 101 / 2 7 104 / 3 12 109 / 4 19 116 / 5 28 125
sum1 73 sum2 655
after [3, 4, 7, 12, 19, 28] [100, 101, 104, 109, 116, 125]
0 3 100 / 1 4 101 / 2 7 104 / 3 12 109 / 4 19 116 / 5 28 125
sum1 73 sum2 655
stable
```

**独立推导**:`build(n, base)` 造 `x=[]` 再 append `i*i+base`
- `build(6,3)` = `[3,4,7,12,19,28]`,和 `3+4+7+12+19+28 = 73`
- `build(6,100)` = `[100,101,104,109,116,125]`,和 `100+101+104+109+116+125 = 655`
- 第 2 步 `clobber(40)` × 5 轮蹂栈,第 3 步重读 ⇒ **必须与第 1 步逐字相同**

**判定:17 行全部一致。** 关键是 `after` 那行与第 1 步的元素行**逐字相同**,
且 `sum1/sum2` 重算后仍是 73/655 ⇒ **返回的数组在 clobber 之后仍然有效**,
不是被优化掉的死对象。派单问的这一点得到肯定回答。

**活性实测:**`a1 := build(6, 3)` → `build(6, 30)` ⇒ 变红(live)。

**两个如实记录的小观察:**
- `clobber(40)` → `clobber(0)` 后 golden 仍绿。这是**正确**的:
  去掉对手后测试当然应该继续通过。它证明不了「clobber 能抓到覆盖」,
  只证明「正常路径没被破坏」。要证明后者需要真的注入内存 bug,本批做不到。
- `if sum1 == last1 && sum2 == last2` → `if (true)` 后 golden 仍绿。
  原因是这个条件**本来就在成立**(73==73、655==655),所以 `stable` 这个 token
  是**冗余**的——同样的信息第 13、17 行已经用数字打出来了。
  .eko 自己也写了「这条断言**只是补充**,元素级打印才是主力」——**诚实**。

---

### 4.8 `nogc_oom_align_16` —— 判定:**golden 一致,但「对齐」无法判定**

**派单问:这个用例怎么检查对齐?语言里能拿到指针吗?** ——
**拿不到。语言里没有指针类型、没有地址运算符、没有 alloc 内建。
所以「检查每个指针 16 字节对齐」这条要求,在 `.eko` 里字面不可实现。**

**实测**(rc=0,5 行):
```
rounds= 300  kmax= 48
objs_checked= 14400
len_bad= 0  stamp_bad= 0
spill_bad= 0  str_bad= 0  canary_bad= 0
ALIGN_16_OK
```

**独立推导:**`objs_checked = 300 轮 × 48 个 = 14400` ✓;
所有 `bad` 计数器应为 0 ✓。

**判定:**
- **golden 内容:一致**(5 行全对,`objs_checked=14400` 可独立复算)
- **「≥16 字节对齐」是否被验证:无法判定 —— 未被验证**

**不是恒真断言**(活性实测 3/3 全活,说明这些计数器真的在计数):
| 注入 | golden 仍绿? |
|---|---|
| `if (a[1] != 0)` → `!= 1`(让 spill 条件必然成立) | no (live) |
| `if (len(a) != k)` → `!= k+1` | no (live) |
| `ROUNDS = 300` → `150`(压力减半,`objs_checked` 应变 7200) | no (live) |

**但它验证的是「后果」不是「对齐」。** `nogc_oom_align_16.eko:20-25` 自己论证得很清楚:
对齐错了 → 对象横跨块边界 → **读回来的数不对**;所以只能观测后果。
`:46` 又自己承认:

```
// 本用例**不能**替代对齐的逐字验证(那需要 C++ 侧探针,见 findings §5)。
```

⇒ 方案 §2 dim5-row4「连续分配并检查每个指针 16 字节对齐」
**在语言层无法达成,已被静默替换为更弱的代理,且代理的局限写在 .eko 里。**
→ 记为 **F5**。**判定:一致(就其实际测内容而言)/ 无法判定(对齐本身)。**

---

## 5. 发现清单(按严重度)

### F1 【高】27 个 nogc 用例在**所有**已交付 runner 里都跑在 mark-sweep 上,arena 从未被门禁执行

- `run_all_expected.py:95` = `[EKO, "--no-cache", path]`,**不传 `--gc*`**;
  而**默认后端是 GC**——实测默认 `collections=11`,与显式 `--gc=mark-sweep` 同值
- `run_gc_matrix.py:184` 把 `nogc_` 前缀从 **A 格**(声明+mark-sweep)**跳过**,
  它们落到 **C 格 = 不声明 + `--gc=mark-sweep`** ⇒ 仍是 GC
- 含 `--gc=none` 的 **B/D 格未实现**(实测输出「未实现: B/D 格」)

**⇒ 「无 GC 套件」在门禁层面的实际后端覆盖率是 0/27。**
方案 §0.1 引的 `CHANGE-DEFAULT…md` §7「默认路径覆盖 = 0」,
在加了这 27 个 golden 之后**仍然是 0**,只是这次是「有 golden 但没跑过 arena」,
比原来更隐蔽——因为 27 个绿色用例看起来像进展。

我自己补跑的 27×2 后端交叉(§3 `none==gs` 全 True)是**目前唯一的**跨后端证据,
它不在任何门禁里。

### F2 【高】`nogc_mode_oracle` 的模式断言未接线,golden 对分配量完全真空

- golden 30 字节 / 2 行,全是常量;`churn(30000)` → `churn(1)` 仍全绿(实测)
- 探针数据有区分度(11/1756 vs 0/30004,实测)
- 但 `run_gc_matrix.py` 的 `parse_mode_assertion()` 只是预留接口,B/D 格未实现
- ⇒ 方案 §4.1 的 B 格「唯一作用是钉死命令行不能覆盖显式声明」**目前无人看守**

### F3 【高】`run_gc_matrix.py` 的默认 exe 路径不可用 → 默认调用 0/103

`test/run_gc_matrix.py:84`:
```python
EKO = os.environ.get("EKO_BIN") or os.path.join(ROOT, "interpreter", "ekoc.exe")
```
而 `interpreter\` 下 **DLL 数 = 0**(`Get-ChildItem interpreter -Filter *.dll` → 0),
exe 是动态链接的 ⇒ 直接 `0xC0000135`。实测:

```
# 不设 EKO_BIN(脚本默认路径)
==== 103 cases: 0 passed / 103 failed (A/C) ====      全部 rc=3221225781(=0xC0000135)

# 设 EKO_BIN=build\baseline\ekoc.exe
==== 103 cases: 103 passed / 0 failed (A/C) ====
```

**如实说明:我第一次跑就踩了这个坑,得出「脚本全坏」的错误结论;设对 `EKO_BIN`
后是 103/103 通过。** 脚本逻辑没问题,但**默认路径不可用**这一点会让任何
没设环境变量的人得到 100% 假红。`interpreter\ekoc.exe` 与
`build\baseline\ekoc.exe` 是同一二进制(同 sha256),差别只在 DLL。

### F4 【中】`nogc_oom_controlled` 不断言 OOM,却输出 `OOM_CONTROLLED_OK`

见 §4.2。golden 内容正确、注释诚实,但:
- 派单 §2 dim5-row1「断言是 `OutOfMemoryError` 且 rc 明确」**未达成**
- 末行 token 名与它实际断言的东西不符(误导性标签)
- 受控 OOM 能力**实测存在**(`rc=1` + `RE_RUNTIME: OutOfMemory: requested 408 bytes`),
  缺的只是把它接进门禁的机制(`--max-heap` + 允许非零 rc 的 runner)
- 附带修正一条方案里的旧结论:「现状 `gc_oom.eko` 是 `0xC00000FD` 栈溢出」
  在本用例上**不成立**,是受控 OOM

同类替换还发生在 `nogc_oom_no_free_in_none`(其 `.eko:24-32` 同样写明
「门禁里做不到 `bytes_freed`/`collections` 断言」)。**维度 5 的 6 个用例
全部用数据层代理替代了 stats 层断言**,这是自觉的,但结果是
**维度 5 在门禁里没有任何一条真正验证 arena 语义**。

### F5 【中】`nogc_oom_align_16` 无法验证 ≥16 字节对齐

见 §4.8。派单的要求在语言层字面不可实现(无指针)。已被替换为后果代理,
局限写在 `.eko:46`。⇒ 方案 §4.3 标记位方案的**硬前置条件至今未被任何自动化验证**,
而 §6 的 V4 还在等 M1-B 线。

### F6 【低】`nogc_root_survives_churn` 的断言与压力大小无关

`churn(20000)` → `churn(10)`(2000 倍)后 golden 全绿(实测)。
「压力足够」这个前提无人断言。

### F7 【低】`nogc_scope_shadow_redeclare` 固化了块级作用域缺陷 —— 但属自觉表征,非静默固化

golden 内容:
```
scalar-inner 2
scalar-outer 2          <- 若遮蔽生效,外层应是 1
array-inner-len 1
array-outer-len 1       <- 外层 [1,2,3] 的长度被内层 [9] 改写成 1
array-outer [100]
nested-deepest L3
nested-mid L3           <- 两层退出后外层应仍是 L1
nested-outer L3
```
**这三组都是「块级 `:=` 覆盖了外层」的表现,是缺陷不是语义。**
`.eko:11-20` 明确写了「⚠ 本用例记录的是**当前真实行为,不是 Go 语义**」,
并给出根因(`Compiler::parseShortVarDecl` → `storeToName` → `resolveStoreTarget`
第一步 `lookupLocal` 命中外层 x,复用同一槽)与反汇编佐证,还配了
`freshName()` 对照组证明「不同名时槽确实新建」。

**判定:这不是 §4.3 威胁的「静默固化」**,因为它**拒绝假装这是正确行为**。
但它仍是一个**维护陷阱**:一旦有人修好块级作用域,这个用例会变红,
而修的人是好事。**建议登记为已知债并挂上缺陷号**,否则半年后有人
「顺手修好作用域」→ 门禁红 → 可能被误当成新引入的回归而回滚。

### F8 【低】防线 2(哈希清单)未接入门禁,且清单本身漏了 14 个新 golden

- `test/verify_expected_manifest.py` **没有任何调用方**:
  `Select-String tools\*.py, test\run_all_expected.py` 对
  `expected-manifest|expected_manifest|run_gc_matrix` **零命中**(只有它自己的用法说明)
- 清单自身也不自洽,实测 `exit=2`:
  ```
  哈希比对:   89 / 103 一致
  不一致:     0
  未登记（磁盘有清单无）: 14
  退出码 2 —— 框架层问题（golden 清单不自洽）
  ```
- 未登记的 14 个恰好是**维度 1 全部 7 个 + 维度 5 全部 7 个**:
  `nogc_eq_{array,chan,closure,ctrlflow,map,nested,scalar,string}`、
  `nogc_oom_{adjacent_no_overlap,align_16,alloc_zero,controlled,no_free_in_none,small_block}`

⇒ **两个完整维度的新基线目前不受哈希清单看守。**
好消息:已登记的 89 个**哈希全部一致、不一致 0**,说明登记后没人动过 golden。

**防线 1 已落地(实测):** `gen_expected.py:28,35-37` 与 `mkexpected.py:90,47-51`
都有 `--force`,默认拒绝覆盖已有 `.expected`。§4.3 防线 1 ✓。

### F9 【信息】门禁数字是移动靶,再次应验

本次扫描 **27 / 31 / 103**,与派单的 33、方案的 39/76 **全都不一致**。
任何写死用例数的地方都必须改成目录扫描。

### F10 【信息】4 个既有 `nogc_lifetime_*` 仍无 golden

`nogc_lifetime_{escape,nostore_ok,param_ok,scalar_ok}.eko` 有源码有注释、
**仍无 `.expected`**,依旧从不被任何 runner 跑到。
方案 §0.2 把它们列为「反面教材」,本批未清理。

---

## 6. 「空 golden / 平平凡断言」专项(派单点名)

| 用例 | 字节/行 | 是否可疑 | 实测依据 |
|---|---|---|---|
| `nogc_mode_oracle` | **30 / 2** | **是(真空)** | `churn(30000)`→`churn(1)` 仍全绿 |
| `nogc_scope_loop_reuse` | 61 / 2 | 否 | checksum `10000900000` 手算可复算;3/3 注入全活 |
| `nogc_root_globals` | 66 / 4 | 边缘(最薄) | 4 行全是值,无 `bad` 计数器、无 OK token、无负向对照 |
| `nogc_oom_adjacent_no_overlap` | 105 / 5 | 否 | checksum `449985000` = Σ_{i=0..29999} i,**精确可复算** ✓ |
| 其余 23 个 | ≥119 | 否 | 全部有 `*_bad`/`*_violations` 计数器或元素级打印 |

**`nogc_oom_adjacent_no_overlap` 值得单独表扬**:`cells= 30000`、
`checksum= 449985000`。我独立复算 `Σ_{i=0}^{29999} i = 29999×30000/2 = 449985000`
—— **精确吻合**。这种「可独立复算的数」正是 .eko 注释里说的
「链没断且顺序没乱需要一个能独立复算的量,印常量等于没断言」。

**关于「两种模式必然相同 ⇒ 判据没区分度」这条担忧,实测确认成立:**
27/27 的 `--gc=none` 与 `--gc=mark-sweep` 输出逐字节相同(§3)。
**但这不是缺陷** —— 维度 1 的定义就是「必须逐字节相同」,
把它当成判据等于在断言「两种后端行为一致」,这个断言本身是有意义的
(它会在后端分叉时报警)。真正没区分度的是 F2 说的**模式断言**那一层。

---

## 7. 没验 / 明确不声称的部分

诚实划界,以下**我没验**:

1. **native 后端**(`--target=native`)下这 27 个用例是否一致 —— 未跑。
   方案 §6 V6/V7 说 native 有 3 项硬阻塞、归 B3。
2. **`gen_expected.py` / `mkexpected.py` 是否真的被用来生成过这 27 个 golden** ——
   我只能证明 golden 内容正确,**无法证明生成路径**。git 里它们是 untracked,
   无历史可追。§4.3 威胁问的是「内容对不对」,这一项我答了;
   「是不是手滑生成的」只能由 F8 的清单制度长期看守。
3. **C++ 侧的 16 字节对齐**(F5/V4)—— 语言层做不到,需 C++ 探针。
4. **13 例阶段 B 用例** —— 本批这 27 个里不含阶段 B;B2 未落地,无法验。
5. **`nogc_eq_map` / `nogc_eq_array` 的 55/56 行 golden 我只做了
   「机器比对 + 人工扫读」,没有逐行手推**(抽审 8 例才是逐行推导)。

---

## 8. 复核命令

```powershell
$env:EKO_BIN = 'D:\project\litematica-preview\ekolang\build\baseline\ekoc.exe'
Set-Location 'D:\project\litematica-preview\ekolang'
(Get-FileHash $env:EKO_BIN -Algorithm SHA256).Hash.ToLower()   # 1992e8cc...

# 目录扫描(门禁数字的唯一真相来源)
Get-ChildItem test -Filter 'nogc_*.expected' | Measure-Object | % Count   # 27
Get-ChildItem test -Filter 'nogc_*.eko'       | Measure-Object | % Count   # 31
Get-ChildItem test -Filter '*.expected'       | Measure-Object | % Count   # 103

# 默认后端是 GC(不是 arena)
& $env:EKO_BIN --no-cache --gc-stats test/nogc_mode_oracle.eko 2>&1 | Select-String 'collections|objects_alive|bytes_freed'
#   默认:  collections: 11  objects_alive: 1756  bytes_freed: 11525184
#   --gc=none: collections: 0   objects_alive: 30004 bytes_freed: 0

# 受控 OOM 能力实测存在
& $env:EKO_BIN --no-cache --gc=none --max-heap 8388608 test/nogc_oom_controlled.eko
"rc=$LASTEXITCODE"   # 1,且 stderr 有 RE_RUNTIME: OutOfMemory: requested 408 bytes

# B/D 格未实现 / nogc 落到 C 格(= mark-sweep)
python test\run_gc_matrix.py 2>&1 | Select-Object -Last 6

# 默认 exe 路径不可用(F3)
Remove-Item Env:\EKO_BIN -ErrorAction SilentlyContinue
python test\run_gc_matrix.py 2>&1 | Select-String 'cases:'

# 防线 2:清单不自洽 + 14 个未登记
python test\verify_expected_manifest.py 2>&1 | Select-String '哈希比对|未登记|\[P0\]'

# 防线 1:已落地
Select-String -Path test\gen_expected.py,test\mkexpected.py -Pattern '\-\-force'
```

我的临时脚本(已删除,未进仓库):
`y2-derivation-sealed.md`(开 golden 前写定的推导)、
`y2_cmp.py`(8 例逐字节对账)、
`y2_all.py`(27 例 × 3 后端全量)、
`y2_mut.py` / `y2_mut2.py`(副本上的故障注入,断言锚点唯一)。

---

## 9. 一句话给实现线

**27 个 golden 的内容是对的,这一点可以放心;但不要把「27 个绿色」读成
「无 GC 路径已被验证」—— 门禁一次都没在 arena 上跑过它们(F1),
模式断言还没接线(F2),维度 5 的 6 个用例全部用代理替代了 stats 断言(F4/F5)。**
