# B04-E7 变异加固 + E16 防洗白机制 —— 收口报告

> **性质:一半是写者,一半是只读复核者。**
> 我**改写**的文件只有 9 个(4 对 `.eko`/`.expected` + `test/verify_expected_manifest.py`),
> 逐个列在 §1 并附 sha256。未执行任何 git 写操作,
> **从未对仓库跑过 `verify_expected_manifest.py --update`**,
> `.expected-manifest.json` 一个字节都没动(§1 有前后对照)。
> 其余仓库文件(`Compiler.hpp` / `ci_check.py` / `gen_unit_tests.py` / `run_gc_matrix.py` /
> `doc/收口清单-20261001.md`)全部只读。
> 新建的仓库文件只有本文一份(`doc/b04-E7-mutation-hardening.md`)。
> 所有变异副本、探针、沙箱都在 `%TEMP%\opencode\e16e27\`,**收尾已整目录删除(复核:不存在)**。
>
> **标签约定**(§8 纪律 4):`[实测]` = 我这次跑出来的;`[分析]` = 我读码得出的,没有单独跑实验。
> 否定结论(不可绿 / 不可杀 / 测不了)与肯定结论同等对待,见 §6。

---

## 0. 结论(一句话)

**E16/E26/E27 三项的「机制」部分都已落地并有反证:**
E26/E27 两个用例的空洞断言被换成 9 场景 / 3 段的真断言,合计 **171 个变异杀死 165 个**,
**剩下的 6 个全部逐个论证过为什么不可杀**(不是「没查到」,是语言层无法观测);
E16 的两道闸在沙箱里 **48/48 条断言通过,含 4 组反向自检**(把闸拆掉后攻击必须重新得逞)。
**但 E16 本身还没关闭**:仓库现状仍是 **exit 2 / 22 条 P0**,而且
`verify_expected_manifest.py` **至今没有任何调用点**(§7.5),这两条按设计就该红着等人处理。

---

## 1. sha256 锚定(收口清单 §8 纪律 2)

被测二进制:`build\baseline\ekoc.exe`
`1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79`(1333206 B)
—— 与本轮开工时逐位相同,`[实测]` 用 `Get-FileHash` 复核两次。

文本文件按 CRLF→LF 归一后取 sha256(与清单算法一致):

| 文件 | sha256(归一后) | 原始字节 | 本轮 |
|---|---|---|---|
| `test/nogc_alias_arena_adjacent.eko` | `18520ec009919176d18af22d3b6c88b1c89a38a666e03d27d780266c42343feb` | 23406 | 改写 |
| `test/nogc_alias_arena_adjacent.expected` | `0350d180094d61df0dde487e04a89d718043871edc6eafa89fa47f2bc4553a36` | 1026 | 改写 |
| `test/nogc_root_survives_churn.eko` | `04de782f58d84e0513597b6914f2c5bab1008687a5068429b6efbe470e582f03` | 12003 | 改写 |
| `test/nogc_root_survives_churn.expected` | `f957786d72c4019823f71f1de374c0da13ab9e25d180a96a99763ea4e85571c0` | 513 | 改写 |
| `test/nogc_scope_loop_reuse.eko` | `0169311aa85ef36907393e45cac1503a2a1602d6593a72f46766c9a434cda80c` | 16213 | 改写 |
| `test/nogc_scope_loop_reuse.expected` | `66a68e70805f55c31df2a1b5797c677a98b5d6c9fcd44ee22a5f437fbaad5af5` | 590 | 改写 |
| `test/nogc_scope_shadow_redeclare.eko` | `e6d424fa7756a05497f69cff128fe79a011c2a5c3debf981a55fbf9e899cbb87` | 13714 | 改写 |
| `test/nogc_scope_shadow_redeclare.expected` | `22ee30fe23b5ff12b863f190e3cf3b57b3484226403005cad69cf9d4f4c55cc2` | 751 | 改写 |
| `test/verify_expected_manifest.py` | `ba29d380adccc07a6fc434b3e7bb11e9a09cdc87ce7901dd22f24ece02d5c934` | 45690 | 重写 |
| `test/.expected-manifest.json` | `67e717549bcdcd025d09308dd130b09020fc87481fb55b89e242788240a90209` | **15192** | **未动** |

> `.expected-manifest.json` 的 sha256 与字节数与本轮开工时完全一致(`67e717549bcdcd02…`,15192 B),
> `[实测]` 收尾时重算过一次。**这就是「没跑过 `--update`」的证据**,不用靠自述。

---

## 2. 交付物的绿色状态

`[实测]` 4 个用例 × 3 种后端(`--no-cache`,`cwd=ekolang`),**12/12 逐字节相同、rc 全 0**:

| 用例 | default | `--gc=none` | `--gc=mark-sweep` |
|---|---|---|---|
| `nogc_alias_arena_adjacent` | ✅ | ✅ | ✅ |
| `nogc_root_survives_churn` | ✅ | ✅ | ✅ |
| `nogc_scope_loop_reuse` | ✅ | ✅ | ✅ |
| `nogc_scope_shadow_redeclare` | ✅ | ✅ | ✅ |

---

## 3. E26 —— `nogc_root_survives_churn`:「断言与压力大小无关」

> 收口清单 L147:「E26 | `nogc_root_survives_churn` | 断言与压力大小无关 `[实测]` Y2 F6」

### 3.1 原状为什么空洞

原版压力段只做 `keep = tmp; return tmp`,而 `tmp` 每轮都是字面量 `[1..10]`:
返回值与 `n` 无关,**而且从未被打印** —— 压力大小在 stdout 上零痕迹。
所以「断言与压力大小无关」不是用例的缺陷,是**断言根本不存在**。

### 3.2 改法(两处,缺一不可)

1. **返回值改成二次敏感的累加器**:`acc = acc + i` ⇒ `acc = CHURN*(CHURN-1)/2 = 199990000`,打印为 `churn_acc`。
2. **压力段自己打印它的证据**(`churn()` 函数体内部):
   - `churn_iters` = 循环自己的计数器 `i` = `20000`
   - `churn_keep keep[0], keep[8], keep[9]` = `keep` 指向的那次分配的三个槽,末槽每轮写成 `10*n + i`

第 2 点是被变异逼出来的:`[实测]` M11 把 `var churn_acc = churn(CHURN)` 换成常量 `199990000`
**最初是 SURVIVED** —— 因为只看返回值,外面一个常量就能顶替掉整个调用。
把证据挪进函数体之后,四种坏法在 golden 上**互不相等**:

| 坏法 | `churn_keep keep[9]` |
|---|---|
| 真(最后一次分配的别名) | `10*CHURN + CHURN-1 = 219999` |
| 退化成第一次分配 | `10*CHURN + 0 = 200000` |
| 末槽不写(留字面量 `10`) | `10` |
| 末槽只随 `n` 变 | `10*CHURN = 200000` |

### 3.3 `.expected` 是手推的,不是「跑一次存下来」

`[实测]` 逐项手推后与实跑逐字节吻合:`churn_acc = 20000*19999/2 = 199990000`、
`churn_keep = 1 9 (10*20000 + 19999) = 219999`、`root_digest = 806`。
中途还修掉一个源码里的坏字节(第 184 行一个 U+FFFD)。

### 3.4 变异结果

`[实测]` **45 个变异,43 KILLED,2 SURVIVED**。含 E26 本尊(M26 类:压力大小 `20000 → 3`,
`churn_acc` 与 `churn_keep` 同时变)在内。

**两个存活者(不可杀,不是没查):**

| ID | 变异 | 为什么不可杀 |
|---|---|---|
| **M25b** | 把 `r_arr` 换成**内容完全相同**的等长新数组 | 语言层没有 `id()` / `addr()`,容器**身份**在 stdout 上没有任何投影。`[实测]` 我对内置函数表逐个查过,没有可拿到地址的入口 |
| **M42** | 写成 `keep = tmp` 之后再写 `tmp[9] = …`(顺序反了) | 语义等价:两种顺序下 `keep[9]` 都等于同一轮的 `10*n + i = 219999`。**它不是缺陷,是等价变异** |

---

## 4. E27 —— `nogc_scope_shadow_redeclare`:根因定位与 9 场景钉死

> 收口清单 L148:「E27 | `nogc_scope_shadow_redeclare` | 固化了块级作用域缺陷 —— 但属**自觉表征**(标注过),非静默固化 `[实测]` Y2 F7」

### 4.1 根因(`[分析]`,读码定位,逐行复核过)

| 位置 | 事实 |
|---|---|
| `Compiler.hpp:2419 parseBlock()` | **完全不碰 `scope`**:没有 push、没有 pop、没有新建 locals 表 ⇒「块」在字节码生成期**根本不是一个作用域**,`scope.locals` 是整个函数一张平表 |
| `Compiler.hpp:427 lookupLocal()` | 在那张平表里查,查到就返回同一槽 |
| `Compiler.hpp:2484 resolveStoreTarget()` | 第一步就是 `lookupLocal`(`:2485`)⇒ 命中就 `return 0`(STORE_LOCAL **同槽**),**永远到不了 `declareLocal`** |
| `SemanticAnalyzer.hpp:1085 analyzeShortVarDecl` | 语义阶段**有**作用域层 ⇒ 块内换个新名字能过、块外读不到(`变量 'y' 未声明`)。**只有「同名」这一档在字节码侧漏了** |

### 4.2 本轮修正了旧注释里的一个错误结论

旧注释写「嵌套 func 是真作用域,所以函数层的遮蔽语义成立」。**实测不成立** —— 函数级同样写穿,
只是走另一条分支:`lookupLocal` 在内层函数的新 scope 上查不到 ⇒ 落到 `:2490` `lookupInChain` →
`:2493 addUpvalue` ⇒ **STORE_UPVALUE 写的是外层那个槽**。
第三条路径:顶层名进了 `globalNames_`(`:2497`)⇒ STORE_GLOBAL。

**三条写穿路径全部被钉住:**

| 路径 | 编译器位置 | 用例里的观测点 | golden |
|---|---|---|---|
| 块级同名 → STORE_LOCAL 同槽 | `:2485` | `shadow_scalar_inner` / `shadow_scalar_outer` | `2` / `2` |
| 函数级同名 → STORE_UPVALUE 写外层槽 | `:2490-2495` | `func_same_inner` / `func_same_outer` | `IN` / `IN` |
| 全局同名 → STORE_GLOBAL 改全局 | `:2497-2499` | `global_before` / `global_inside` / `global_after` | `GLOBAL` / `LOCAL` / `LOCAL` |

### 4.3 判据形态:为什么不能只是 `print`

单纯 `print("outer", x)` 能挡住「行为变了」,**挡不住「判据本身变成死代码」** ——
把 `x` 换成一个恒定的新数组,print 照旧、门禁照绿。所以:

- 每个场景的判断写成 `if (c) { leak_count += 1 } else { noleak_count += 1 }`
  —— 检查与它的计数器在**同一条语句**里,删不掉其中一个;
- 每个场景的返回值折进 `digest`,「场景没跑」也会变;
- 加 `mid_pre` / `pre` 两个**中间层基线**打印 —— 没有它们中层写穿不可观测(`[实测]` M18c/M26),
  外层的初值也没被钉住(`[实测]` M54);
- 末尾保留显式标记行 `KNOWN_DEFECT block_scope_no_shadow`:
  **将来有人修好块级作用域,本用例必须变红,那是对的变红**,修好了就该显式改 golden,
  而不是让门禁悄悄继续绿。

### 4.4 `.expected` 手推

`[实测]` `digest 142 = 9 个泄漏场景 × 12 + 2 个对照 × 7 + 2 = 108 + 14 + 2`。
`leak_count 7 / noleak_count 2` = 9 个场景中 7 个观测到写穿、2 个是阴性对照。

### 4.5 变异结果

`[实测]` **68 个变异,66 KILLED,2 SURVIVED**。

**两个存活者(都是等价变异):**

| ID | 变异 | 为什么等价 |
|---|---|---|
| **M18c** | 只把**中层**换成新名 `x2 := "L2"`(内层仍叫 `x`) | 最内层永远用同一个名字 `x` 写穿,中层那一次写穿在**任何**观测点上都被完全覆盖:`mid_pre` 两种形态都读 L2,`mid` / `outer` 两种形态都读 L3 |
| **M26** | 场景 4 的判据读 `ctl_arr` 而不是 `x` | 两者长度都是 4,两侧输出完全一致 |

---

## 5. 顺带加固的两个用例(同属「与压力大小无关」这一类)

### 5.1 `nogc_alias_arena_adjacent` —— `[实测]` **34/34 KILLED**

含 Y7 报告里那个**原版存活**的变异(M01:延迟回读被改回「回读刚写过的槽」)、
以及 M23「把两条延迟回读挪到本轮写之后」(顺序依赖的另一半,golden 变成 199984 次违规)。
M15 / M19 / M24 是「与压力大小无关 / 跨对象」那一族。

> **一个方法论插曲,值得记下来:** 第一次重跑时 M23 报的是 `SETUP-ERROR / PATTERN-NOT-FOUND`,
> 不是 SURVIVED —— 变异根本没装上(锚点与 `.eko` 当前文本不一致)。
> 这两者必须分开记,否则会把「没测到」当成「杀不掉」。修好锚点后 M23 正常 KILLED。

### 5.2 `nogc_scope_loop_reuse` —— `[实测]` **22/24 KILLED**

原有 `checksum 10000900000` 一行**逐字保留**,新增的都是加法不是改写。

---

## 6. 六个不可杀变异,逐个说清(§8 纪律 4)

| 用例 | ID | 类别 | 论证 |
|---|---|---|---|
| `loop_reuse` | **M17** | 在 `buf` 与 `guard` 之间插一次别的分配,破坏相邻性 | 守卫**从不被步进**。守卫与缓冲区的相邻关系在 stdout 上没有任何投影 —— 只有「守卫被写了」才有痕迹,「守卫挨着谁」没有 |
| `loop_reuse` | **M24** | 让守卫哨兵族与缓冲区值域重叠 | 同上:哨兵族的**选取**只在被踩到时才可观测;值域重叠后两种取值给出同一批输出 |
| `churn` | **M25b** | 换成内容相同的等长新数组 | 无 `id()`/`addr()`,容器身份不可观测(`[实测]` 内置函数表逐个查过) |
| `churn` | **M42** | 写入顺序反了 | 语义等价,两种顺序 `keep[9]` 都是 219999 |
| `shadow` | **M18c** | 只改中层变量名 | 等价:中层写穿被最内层完全覆盖 |
| `shadow` | **M26** | 判据读另一个等长数组 | 等价:长度同为 4,输出完全一致 |

**诚实标注:** M17 / M24 是**真阳性**(它们确实改变了「守卫与缓冲区相邻」这一事实,
而这一事实在当前语言里无法观测);M25b / M42 / M18c / M26 是**等价变异**
(改坏了但行为不变,本就不该被杀)。四个存活者没有一个是「我懒得设计断言」。

---

## 7. E16 —— 让 `--update` 不再是「先改 golden 再登记就合法」

> 收口清单 L130:「E16 | 防线 2 | 哈希清单**未接入门禁**且漏 14 个;`--update` 补齐后**会引入新漏洞**(Y4 实测复现了绕过路径) `[实测]` Y2 F8 / Y4 §3.3 / Y5 §6.1 / Y8」
> L176-181(D3):「Y4 §3.3 实测复现了 `--update` 会引入绕过路径。所以『跑一次 `--update` 补齐』**不等于**收口完成。
> 需要一个不让 `--update` 变成『先改 golden 再登记就合法』的机制。」

### 7.1 机制:两道闸 + 一层自检

`test/verify_expected_manifest.py` 已重写(schema v2):

- **闸 1 — append-only。** `--update` **只能为未登记的文件新增登记**;
  任何「已登记且磁盘哈希不同」的条目一律 **exit 2 拒绝写入**,并打印逐条差异 + 指向 `--amend`。
  每个条目记 `first_registered_sha256`(首次登记时**永久冻结**)与 `amendments[]` 链
  `{from, to, at, reason}`。`build_manifest(…, new_names)` 只认调用方点名的新增,
  **其余条目从旧清单原样搬运**,sha256 一个字节都不刷新。
- **闸 2 — 复现。** `--update`(仅新增)与 `--amend` 都要先用**固定的基线 exe**(`$env:EKO_BIN`,
  默认 `interpreter\ekoc.exe`)在 `--gc=none` 与 `--gc=mark-sweep` **两个后端下各跑一遍**,
  要求 stdout **逐字节**等于 `.expected`,否则拒绝登记。
- **`--amend` 的理由门:** `--reason` 至少 8 字,且不在 `PLACEHOLDER_REASONS` 里
  (`修好了` / `更新` / `regen` / `n/a` … 共 25 个占位词)。
- **v2 条目不变量自检**(`check_entry_invariants`):`amendments[0].from == first_registered_sha256`、
  `amendments[i].to == amendments[i+1].from`、`amendments[-1].to == sha256`、
  `amend_count == len(amendments)`。**直接编辑 JSON 换哈希而不留链,至少一条对不上 ⇒ P0。**
- **schema v1 清单本身是 P0**(「闸 1 未生效」)—— v1 没有修订历史,`--update` 仍能覆盖历史哈希。
- 新增 `--dry-run`(只说不做)与 `--verify-ekoc`。

### 7.2 沙箱验证:`[实测]` 48/48 条断言通过,含 3 组反向自检

沙箱建在 `%TEMP%\opencode\e16e27\sandbox`(仓库一个字节没动,`sandbox removed: True`)。
脚本自己也被复制进沙箱再跑,注入只发生在沙箱副本上。

| 组 | 内容 | 结果 |
|---|---|---|
| A | 一对自洽文件 + v2 清单 → verify exit 0 | 5/5 ✅ |
| B | 改 golden 后 `--update` → **exit 2**、清单 sha256 未变、错误 golden 未被登记成合法 | 7/7 ✅ |
| C | 加一份与 `.eko` 毫无关系的基线 → **登记不进去**(正是 Y4 §3.3 实验 2) | 5/5 ✅ |
| D | 正向面:`--dry-run` 不写盘;真能复现的新基线**登记得进去**,同一轮里 bogus 仍进不去 | 7/7 ✅ |
| E | `--amend`:占位理由拒 / 过短理由拒 / 没给理由拒;正当理由放行,`first_registered_sha256` 不变,四元组齐全 | 13/13 ✅ |
| F | 手工抹掉 `amendments` → verify 报「有人手工改了清单绕过 --amend」 | 3/3 ✅ |
| G | 清单降级成 schema v1 → verify 报 P0「闸 1 未生效」 | 2/2 ✅ |
| **H** | **反向自检(没有这组,A~G 的 PASS 一律无意义)** | 6/6 ✅ |

**H 组逐条(这是本次工作最关键的一节):**

| ID | 拆掉什么 | 攻击是否重新得逞 | 说明 |
|---|---|---|---|
| **H1 / H1b** | 闸 2(`reproduce_expected` 直接 `return True`) | **得逞**:`--update` exit 0,bogus 登记成功,verify 也 exit 0 | ⇒ 闸 2 确实是拦它的 |
| **H2 / H2b** | 闸 1(不再拒绝已登记条目) | **部分得逞**:`--update` exit 0,磁盘哈希被写进清单,`amendments` 仍空 | ⇒ 闸 1 确实是拦写的 |
| **H2c** | 闸 1 **+** v2 条目不变量 | **彻底得逞**:错误基线完全洗白,verify exit 0 | ⇒ **两层各自都在起作用**,单拆一层不够 |
| **H3** | `--amend` 的理由检查 | **得逞**:占位理由 `修好了` 也能放行 | ⇒ 理由检查确实是拦它的 |

### 7.3 沙箱实验顺带抓出我自己写的两个 bug(都已修)

`[实测]` 这两个都是「拒绝机制自己崩掉」型的,崩掉就等于没有:

1. **`os.path.relpath(EKO, ROOT)` 跨盘符抛 `ValueError`**
   (`$env:EKO_BIN` 指到别的盘时,`--update` 直接抛栈而不是干净拒绝)。
   已加 `disp_rel()`,跨盘退回绝对路径。三处 `relpath` 全换掉。
2. **闸 1 拒绝分支里的 `%s` 与元组不匹配**
   `for n in changed:` 里 `n` 是 `(name, old, new)` 三元组,
   `say("... --amend %s ..." % n)` 抛 `TypeError: not all arguments converted during string formatting`,
   于是**拒绝路径 exit 1 而不是 exit 2,而且不给 `--amend` 指引**。
   顺带修掉了 `old` 被循环变量遮蔽(会把 `build_manifest` 的入参变成一个哈希字符串)。

> 这两条说明:**沙箱实验本身也要有反向自检**。B 组第一次跑出来的 `rc=1` 不是「闸放行了」,
> 是「闸崩了」。如果只看 rc==0/2 会不会把这两种混为一谈。

### 7.4 这两道闸**不能**做什么(必须写下来)

1. **不判断 golden 的内容对不对。** 只回答「有没有程序能产出这份基线」。
   「改 `.eko` 让输出变成另一个错的样子,再 `--amend`」这一对**仍然合法**——
   机制只能保证它留下一条 `{from,to,at,reason}` 的**不可静默销毁**的记录,判对错仍然在 review。
2. **不判断「同一份输出是否也该在另一种 GC 后端下一致」。** 闸 2 要求的双后端一致
   只是为了防止「用某一后端的偶然行为固化成基线」,不是 Y5 那个维度本身。
3. **拦不住全量重写 JSON。** 清单不是 append-only 存储层:有人把 `first_registered_sha256`
   和 `sha256` 一起改成新值、`amendments` 留空,自检会全过(它是自洽的假历史)。
   `[分析]` 这一条需要 git 历史或签名才能补上,超出本轮范围。
4. **`gen_unit_tests.py` 是一条没被守住的写路径**(§7.5)。

### 7.5 防线 1 / 防线 4 的判决(`[实测]`,只读复核,sha256 已锚)

| 防线 | 判决 | 依据 |
|---|---|---|
| **防线 1**(`gen_expected.py` / `gen_unit_tests.py`) | **不充分** | `gen_unit_tests.py:137,140` **无任何 flag** 就覆盖 10 份 `.expected`,期望值是 **Python 算的**、从不调用 VM。`gen_expected.py` 是好范例(`--force` 必须显式、拒绝覆盖)。`mkexpected.py` 批量模式是死代码 |
| **防线 4**(GC 矩阵) | **部分** | `run_gc_matrix.py` 按 E1b 有 B/D 格,但**没有任何东西调用它** |

`[实测]` 对 `gen_unit_tests.py` 那条残留的量化缓解:那 10 份 `test_unit*.expected`
**10/10 都在清单里登记、且 10/10 与磁盘哈希一致** —— 也就是说重跑这个脚本会**必然**触发
闸 1 的哈希不符 P0,而不是悄无声息。这只是「会报警」,不是「被拦住」。

`[实测]` 全仓扫描(排除 `build/`):`verify_expected_manifest.py` 与 `run_gc_matrix.py`
**都没有任何可执行调用点**,命中的全是 `doc/*.md` 的文字引用与脚本自己的 docstring。
`ci_check.py` 仍然只跑 `run_all_expected.py --target both` 和 `diff_backends.py`
—— **本轮没有动 `ci_check.py`,这是有意的**:防线 4 的接线依赖 E1b 的独占窗口。

**旁证(不是我的结论,是另一条线自己写下的):** `[实测]` `test/run_gate_all.py`(并发线,
本轮末段新建)第 26-27 行原话:`run_gc_matrix.py` / `verify_expected_manifest.py` **都归 wave4 的线,
不要碰**;它的 `REQUIRED_GATES = ["verify_mode_oracle.py"]`(第 638 行)里没有本轮的校验器。
也就是说「清单校验器没接进门禁」这条,当前**至少三条线独立地知道**,而没有人接 ——
这正是 §9「遗留风险 1」必须留在纸面上的原因。

---

## 8. 仓库现状(刻意保持红)

`[实测]` `python test\verify_expected_manifest.py --out …` ⇒ **exit 2**:

```
清单 schema:            v1（v2 起才有 append-only 修订历史）
  [P0] schema v1：89 条登记没有修订历史，闸 1 未生效
哈希比对:              85 / 106 一致
不一致:                4
未登记（磁盘有清单无）:17
僵尸条目（清单有磁盘无）:0
孤儿基线（有 .expected 无 .eko）: 0
清单条目不变量被破坏:  0
```

**22 条 P0 = 1(schema v1)+ 4(哈希不符)+ 17(未登记)。** 逐条说明:

- **4 条哈希不符就是本轮改写的这 4 份 golden**(`alias_arena_adjacent` / `root_survives_churn` /
  `scope_loop_reuse` / `scope_shadow_redeclare`)。**它们应该红着**:
  修订要由属主线走 `--amend --reason "…"`,由工具强制留痕,这正是 D3 要的东西。
  我没有替别人 `--amend`,也没有 `--update`。
- **17 条未登记**是并发线新加的 `nogc_eq_*` / `nogc_oom_*` / `nogc_lifetime_*_ok` 系列
  (上一轮扫到 14 个,期间又多了 3 个 —— **数字是现场扫的,没有复用上一轮的**)。
  这些也都应该红着,直到有人走 `--update`/`--amend` 并过闸 2。
- **1 条 schema v1** 只有跑一次 `--update`(或 `--amend`)才会被升级。**本轮故意没跑。**

`[实测]` 同一次扫描的语料口径(全部从目录扫出,未硬编码):

| 项 | 实测 |
|---|---|
| `.expected` 总数 | 106 |
| `.eko` 总数 | 145 |
| 有基线(进门禁) | 106 |
| 有 `.eko` 无 `.expected` | 39 |
| 其中 `nogc_*` 无基线 | 1(`nogc_lifetime_escape`) |

### 8.1 一个顺带量到的事实:闸 2 会拒掉 3 份现存基线

`[实测]` 把闸 2 的复现判据套到现存全部基线上:**106 份 × 3 轮 × 2 后端 = 636 次实跑**:

```
hard-fail（一次都没复现出来）: 0
flaky（有时复现、有时不复现）: 3
  nogc_eq_chan.expected        失败 1/6 次
  test_coroutine_args.expected 失败 1/6 次
  test_goroutine.expected      失败 3/6 次
clean:                         103
```

**这 3 份不是基线写错了,是语言自身的并发不确定性。** `[实测]` `test_goroutine` 各跑 8 次:

| 用例 | `--gc=none` | `--gc=mark-sweep` |
|---|---|---|
| `test_coroutine_args` | 2/8 不一致(`1\n2\n999\n` vs `1\n999\n2\n`) | 1/8 |
| `test_goroutine` | **6/8** 不一致(worker 完成顺序每次都不同) | 3/8 |
| `nogc_eq_chan` | `[实测]` 1/6;`[分析]` 名字与症状都指向 channel 收发顺序 | — |
| `nogc_root_survives_churn`(对照) | 0/8 | 0/8 |

⇒ **闸 2 对它们是有代价的**:这 3 份都已在清单或待登记集里(闸 2 只管新增与 `--amend`),
但**将来谁要对它们走 `--amend`,会被闸 2 拒掉**,而拒掉的理由是「这份基线不是程序的函数」。
`[分析]` 我**没有**为此加豁免开关 —— 加了就等于把闸 2 削弱成可协商的。
正确处置是先把并发用例的输出改成顺序无关(或标注为并发 oracle 另设机制),再谈登记。
注意 `nogc_root_survives_churn` 这类非并发用例 0/8 不一致 —— **闸 2 的严格性对确定性用例是零成本的**。

---

## 9. 我做过的与没做过的(分开列)

**做了**

- 改写 4 对 `.eko`/`.expected`,171 个变异逐一验证,165 杀 6 留,每个留存者都给了论证(§3-§6)。
- 重写 `test/verify_expected_manifest.py`(schema v2 + 闸 1 + 闸 2 + 理由门 + 不变量自检 + `--dry-run`),
  沙箱 **48/48**,含 4 组反向自检。
- 修了沙箱实验抓出的 2 个自伤 bug(`relpath` 跨盘、元组 `%s` + 变量遮蔽)。

**没做,并说明为什么**

| 没做的事 | 原因 |
|---|---|
| 对仓库跑 `--update` | D3 的顺序要求「① 先验收 golden 本身」;属主线未定稿前登记等于把洗白合法化。本轮只**验证**机制 |
| 替别人 `--amend` 那 4 份 golden | 修订要留 `reason`,理由该由属主写,不该由我代笔 |
| 改 `ci_check.py` 把清单校验接进门禁 | 不在我的文件所有权内;且防线 4 的接线依赖 E1b 的独占窗口 |
| 修 `gen_unit_tests.py` | 同上,只读 |
| 补齐「全量重写 JSON」的防护(§7.4 第 3 条) | 需要 git 历史或签名,超出本轮范围,已登记为已知缺口 |
| 给并发不确定性用例加闸 2 豁免 | 会削弱机制,见 §8.1 |

**遗留风险(不粉饰)**

1. 清单校验器**至今没有任何调用点**,22 条 P0 是「谁记得跑谁看到」的状态(E16 的前半句仍未关闭)。
2. `gen_unit_tests.py` 的写路径仍在,只靠「10/10 已登记」被动报警。
3. 六个不可杀变异里,M17 / M24 是真阳性 —— 即「守卫与缓冲区的相邻性」这个事实在当前语言里**测不了**。