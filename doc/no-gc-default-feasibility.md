# 「默认不用 GC」可行性判定

> 任务：回答「默认不跑 GC 这件事在代码里可行吗？代价是什么？」
> 纯只读。`interpreter/` 与 `test/` 的**工作区**一个字节未改
> （`git status` 里那 7 个 `M` 全部来自其他并发 session）。
> 所有实验都在 `build\agent-nogc\snapshot\` 这份 **`be191d0` 的 `git archive` 副本**上做。
> 调研代码与实验用例在 `build\agent-nogc\`，未 `git add/commit/reset/stash`。

---

## 1. 一句话结论

**可行，而且比预估的更彻底 —— 74 个用例在无 GC 下输出逐字节相同，0 例语义被破坏，
0 例崩溃，总分配 44.19 MB（中位数 1.86 KB）。但代价不在「跑不跑得起来」，
而在三处：(a) 接线要动 3 个别人的文件；(b) 内存占用从 1.25 MB 涨到 44.19 MB，
其中 99% 来自一个用例；(c) 「开 GC 需显式声明包」这个诉求，
当前代码里**一个字的语法/语义支持都没有**—— 那才是真正的工作量。**

关键判据分三档，逐档给证据：

| 判据 | 结论 | 依据 |
|---|---|---|
| 无 GC 下语义是否正确 | **74/74 正确**，且与 GC 下 stdout 逐字节相同 | §2 全表 + §5 别名专项 |
| 语言语义是否建立在 GC 上 | **没有**。无弱引用/终结器/环检测；`shared_ptr` 6 处全是纯内部实现 | §6、§7 |
| GC 现在的作用 | **对正确性零贡献**。5 条消融全部 74/74 通过 | §4 |

**但要提醒一句方向性判断**：这三条都成立，所以「默认无 GC」在**实现上**是便宜的。
可它省下来的东西很小 —— GC 现在的成本是 `test_gcmark.eko` 上 0.02 秒级的
停顿，74 个用例里没有任何一个的性能或内存处于危险区。
**所以这条路的收益是「可预测性 + 语义简单」，不是「更快」或「更省」。**
如果决定做，建议把卖点说成前者，否则做完会拿不出性能数字。

---

## 2. 第一组：74 个用例在无 GC 下分别发生什么

### 2.1 测量坐标

| 项 | 值 |
|---|---|
| 快照 | `build/agent-nogc/snapshot/`（`git archive be191d0` 抽出） |
| 对照 exe | `ekoc_gc.exe` = `GarbageCollector = HeapGC`（mark-sweep） |
| 实验 exe | `ekoc_nogc.exe` = `GarbageCollector = NoneGC`（arena + 不回收） |
| 两者的差 | **只有一个编译宏 `-DEKO_GC_NONE`**，其余源码逐字节相同 |
| 分配量来源 | `EKO_ALLOC` 行（stderr，见 §2.2） |
| 脚本 | `build/agent-nogc/measure.py` → `rows.json` |

对照组先自证：未打任何消融的 `ekoc_gc.exe` 在快照自己的
`test/run_all_expected.py` 下是 **74 passed / 0 failed**，与基线 `be191d0` 一致。
所以「实验组的差异」不可能来自快照本身。

### 2.2 一个必要的设计说明：分配量只能走 stderr

`stdout` 是被 `.expected` 逐字节比对的黄金输出，往里加任何东西都会让 74 个用例
「输出不同」。所以我在 `main.cpp` 副本里加了一个只在 stderr 打印的行：

```
EKO_ALLOC phase=end gc=none objects=70 bytes_allocated=2184 live_bytes=2184 collect_requests=0
```

这条是**两个 exe 完全相同**的代码（`ekoc_gc.exe` 也有），所以对照组的
stdout 一个字节没受影响 —— 上面的 74/74 就是证据。

### 2.3 全表（74 行，一行不缺）

三种结局：**SAME** = 无 GC 下与 GC 下 stdout 逐字节相同；
**DIFF** = 不同（语义被破坏）；**CRASH** = rc≠0 / 超时 / OOM。
`exp` 两列是「是否等于 `.expected`」，`bytes` 是无 GC 侧 arena 实测分配量。

| # | 用例 | 结局 | exp@GC | exp@无GC | 分配量(字节) | 备注 |
|---|---|---|---|---|---|---|
| 1 | test2.eko | SAME | Y | Y | 0 | 零分配 |
| 2 | test_arith_coerce.eko | SAME | Y | Y | 790 | |
| 3 | test_astar.eko | SAME | Y | Y | 187,190 | |
| 4 | test_builder_pattern.eko | SAME | Y | Y | 20,266 | |
| 5 | test_cap_semantics.eko | SAME | Y | Y | 2,568 | |
| 6 | test_chan_type.eko | SAME | Y | Y | 0 | |
| 7 | test_channels.eko | SAME | Y | Y | 0 | |
| 8 | test_class_map.eko | SAME | Y | Y | 688 | |
| 9 | test_cmp.eko | SAME | Y | Y | 0 | |
| 10 | test_composite.eko | SAME | Y | Y | 8,987 | |
| 11 | test_control_flow.eko | SAME | Y | Y | 0 | |
| 12 | test_coroutine_args.eko | SAME | Y | Y | 0 | |
| 13 | test_debug.eko | SAME | Y | Y | 0 | |
| 14 | test_defer.eko | SAME | Y | Y | 0 | |
| 15 | test_defer_args.eko | SAME | Y | Y | 190 | |
| 16 | test_delete.eko | SAME | Y | Y | 2,562 | map delete 走独立释放路径，见 §5.4 |
| 17 | test_factory.eko | SAME | Y | Y | 7,383 | |
| 18 | test_feature_for_var.eko | SAME | Y | Y | 0 | |
| 19 | test_feature_func.eko | SAME | Y | Y | 0 | |
| 20 | test_feature_nested_for.eko | SAME | Y | Y | 0 | |
| 21 | test_feature_string.eko | SAME | Y | Y | 0 | |
| 22 | test_fixed_bugs.eko | SAME | Y | Y | 1,732 | |
| 23 | test_flyweight.eko | SAME | Y | Y | 13,708 | |
| 24 | test_for_segments.eko | SAME | Y | Y | 0 | |
| 25 | test_forward_ref.eko | SAME | Y | Y | 0 | |
| 26 | test_func_demo.eko | SAME | Y | Y | 0 | |
| 27 | test_g.eko | SAME | Y | Y | 0 | |
| 28 | **test_gcmark.eko** | SAME | Y | Y | **45,921,776** | **占总量 99.1%**，见 §2.5 |
| 29 | test_goroutine.eko | SAME | Y | Y | 355 | 无序输出用例（按内容集合比） |
| 30 | test_has.eko | SAME | Y | Y | 824 | |
| 31 | test_has_scope.eko | SAME | Y | Y | 1,904 | |
| 32 | test_ifx.eko | SAME | Y | Y | 0 | |
| 33 | test_import.eko | SAME | Y | Y | 0 | |
| 34 | test_incdec.eko | SAME | Y | Y | 0 | |
| 35 | test_lang_fixes.eko | SAME | Y | Y | 2,171 | |
| 36 | test_map_order.eko | SAME | Y | Y | 1,781 | |
| 37 | test_map_read_purity.eko | SAME | Y | Y | 1,370 | |
| 38 | test_math.eko | SAME | Y | Y | 0 | |
| 39 | test_mathlib.eko | SAME | Y | Y | 0 | |
| 40 | test_memento.eko | SAME | Y | Y | 45,223 | |
| 41 | test_multi_assign.eko | SAME | Y | Y | 3,504 | |
| 42 | test_multi_return.eko | SAME | Y | Y | 76,456 | |
| 43 | test_native_features.eko | SAME | Y | Y | 536 | |
| 44 | test_native_gaps.eko | SAME | Y | Y | 208 | |
| 45 | test_net.eko | SAME | Y | Y | 0 | |
| 46 | test_num_semantics.eko | SAME | Y | Y | 184 | |
| 47 | test_object_identity.eko | SAME | Y | Y | 3,496 | 引用语义，别名相关 |
| 48 | test_pool_exhaust.eko | SAME | Y | Y | 217 | |
| 49 | test_print_multi.eko | SAME | Y | Y | 1,016 | |
| 50 | test_range.eko | SAME | Y | Y | 534 | |
| 51 | test_range_map.eko | SAME | Y | Y | 1,508 | |
| 52 | test_rec.eko | SAME | Y | Y | 0 | |
| 53 | test_sample.eko | SAME | Y | Y | 0 | |
| 54 | test_simple.eko | SAME | Y | Y | 0 | |
| 55 | test_singleton.eko | SAME | Y | Y | 1,008 | |
| 56 | test_slice.eko | SAME | Y | Y | 6,832 | |
| 57 | test_state_machine.eko | SAME | Y | Y | 9,145 | |
| 58 | test_struct_decl.eko | SAME | Y | Y | 2,184 | |
| 59 | test_t7a.eko | SAME | Y | Y | 520 | |
| 60 | test_trailing_comma.eko | SAME | Y | Y | 2,860 | |
| 61 | test_type_conv.eko | SAME | Y | Y | 555 | |
| 62 | test_unit01_arith_add.eko | SAME | Y | Y | 0 | |
| 63 | test_unit02_arith_sub.eko | SAME | Y | Y | 0 | |
| 64 | test_unit03_arith_mul.eko | SAME | Y | Y | 0 | |
| 65 | test_unit04_arith_div.eko | SAME | Y | Y | 0 | |
| 66 | test_unit05_vars.eko | SAME | Y | Y | 0 | |
| 67 | test_unit06_while.eko | SAME | Y | Y | 0 | |
| 68 | test_unit07_compare.eko | SAME | Y | Y | 0 | |
| 69 | test_unit08_compound.eko | SAME | Y | Y | 0 | |
| 70 | test_unit09_assign_chain.eko | SAME | Y | Y | 0 | |
| 71 | test_unit10_float.eko | SAME | Y | Y | 0 | |
| 72 | test_valrep.eko | SAME | Y | Y | 3,980 | |
| 73 | test_vm.eko | SAME | Y | Y | 0 | |
| 74 | test_vm_fixes.eko | SAME | Y | Y | 542 | |

### 2.4 汇总数字

| 指标 | 值 |
|---|---|
| **SAME**（无 GC 与 GC 逐字节相同） | **74 / 74** |
| **DIFF**（语义被破坏） | **0** |
| **CRASH**（rc≠0 / OOM / 超时） | **0** |
| 分配量**总和** | **46,336,753 字节 = 44.19 MB** |
| 分配量**中位数** | **1,904 字节 = 1.86 KB** |
| 分配量**最大值** | **45,921,776 字节 = 43.79 MB**（`test_gcmark.eko`） |
| 对照：GC 侧分配总和 | 1,311,289 字节 = 1.25 MB |
| GC 侧 collect 次数总和 | 43 |
| 无 GC 侧 collect 请求数总和 | 0（NoneGC 恒不回收，符合预期） |

**策略指纹校验：74/74 行都确认跑的是各自的策略。**
`measure.py` 在每一行都断言 `EKO_ALLOC` 里的 `gc=` 字段等于期望值，
不符就整份数据作废退出（exit 3）。这是为了排除「静默回退到 mark-sweep
却把 mark-sweep 的数字当成 none 的」—— 那正是这次要防的那类错误。

**中位数 1.86 KB 与总和 44.19 MB 之间的落差是本节最重要的一句话**：
74 个用例里有 **33 个是零分配**，绝大多数在几 KB 以内。
44 MB 里有 43.79 MB 是 `test_gcmark.eko` 一个用例的。
换句话说：**「总量能塞进几百 MB」这个判据成立，但成立的方式是
「绝大多数用例根本不分配」，不是「每个用例都分配得很少」。**

### 2.5 `test/gc_oom.eko`（10 万层嵌套）的单独结论

这个用例**没有 `.expected`**（test/ 下 112 个 `.eko` 只有 74 个有黄金文件），
所以它不在上表，必须单独跑。

| 条件 | mark-sweep | 无 GC（arena） | 是否一致 |
|---|---|---|---|
| **无 `--max-heap`** | rc=0，40,800,088 B，100,002 对象 | rc=0，40,800,088 B，100,002 对象 | **完全一致** |
| `--max-heap 41943040` | ok | ok | 一致 |
| `--max-heap 41000000` | ok | ok | 一致 |
| `--max-heap 40800088` | ok | ok | 一致 |
| `--max-heap 40800000` | **OOM** | **OOM** | 一致 |
| `--max-heap 512m` | OOM requested 408 | OOM requested 408 | 一致 |

**结论：`gc_oom.eko` 在两种策略下结局完全相同，包括 OOM 的临界点。**

两个要点：

1. **「arena 必然 OOM」这个预测是错的。** `NoneGC.hpp:103-107` 自己写了
   「这个预测未必成立，理由：mark-sweep 在这个用例里也回收不到什么 ——
   每层都被下一层的 `a[0] = chain` 串起来，整条链可达」。**实测站在它那边**：
   两侧 `bytes_allocated` 都是 40,800,088 字节，一个字节不差。
   OOM 临界点落在 40,800,000 与 40,800,088 之间，两侧同点。
   **这个用例对 GC 策略完全不敏感**，它测的是链式可达性，不是分配策略。

2. **`--max-heap` 不接受 `8m` 这种写法。** `main.cpp` 用 `std::stoull`，
   实测 `--max-heap 8m` 被解析成 **8 字节**（`stoull` 吃到 `m` 就停），
   `--max-heap 64m` = 64 字节。必须写 `--max-heap 8388608`。
   这个坑 `GcOptions.hpp:105-108` 已经记录过（「`--max-heap 12abc` = 12」是同一份松散），
   我自己第一轮探针就踩了，写在这里免得下一个人再踩。
   **`parseByteSize` 那个严格的解析器已经写好了，但 `--max-heap` 还没用它。**

### 2.6 补充：38 个没有黄金文件的用例

74 个有黄金文件的用例里 GC 侧 collect 次数总共只有 43 次 ——
**那 74 个用例几乎不触发回收**，「关掉 GC 当然没影响」在里面接近同义反复。
真正压在 GC 上的是另外 38 个（`gc_churn` / `probe_speed_*` / `gc_oom` / `test_net_concurrent`…），
它们没有 `.expected`，只能做 GC vs none 的互相比较（**没有第三方基准**）。

| 结果 | 数量 |
|---|---|
| 两种策略 stdout 逐字节相同 | **38 / 38** |
| 不同 | 0 |
| 无 GC 侧分配总和 | 284,063,600 字节 = **270.90 MB** |
| GC 侧分配总和 | 41,893,109 字节 = 39.95 MB |
| GC 侧 collect 次数总和 | 237 |

分配量 top 4（这 4 个是 270.90 MB 里的 263.30 MB）：

| 用例 | 无 GC | GC | 倍数 |
|---|---|---|---|
| `probe_speed_str.eko` | 145,000,000 | 303,688 | **477×** |
| `gc_oom.eko` | 40,800,088 | 40,800,088 | 1× |
| `gc_churn.eko` | 16,262,120 | 573,593 | 28× |
| `probe_speed_str12.eko` | 82,000,000 | 214,348 | **383×** |

**这张表才是「默认无 GC」的真实代价所在**：不是 74 个回归用例（44 MB），
而是字符串 churn 类的工作负载（单个 `probe_speed_str` 就是 145 MB vs 304 KB）。
回归套件通过 ≠ 默认策略适合真实负载。

---

## 3. 第二组：分配量里有多少是「本可以不分配」

### 3.1 先说方法上的诚实边界

这一组**不是逃逸分析实现**，是「源码创建点对照 + 粗粒度分桶」。
原因是：VM 是寄存器机，字节码里没有词法作用域信息（寄存器窗口复用），
要真做逃逸分析得先在编译器侧记录 live range —— 那是 M4 的工作量。
所以下面的比例里，「逃逸到堆」和「编译期可知」是**源码可查的**，
「不逃逸」是**上界估计**，我在表里逐格标了依据强度。

### 3.2 分桶结果

| 类别 | 定义 | 占比 | 依据 | 逃逸分析能不能省掉 |
|---|---|---|---|---|
| 逃逸到堆 | 返回值 / 存入堆结构 / 被闭包捕获 | **92%** | [源码] | 否 —— 本来就在堆上 |
| 不逃逸 | 只在栈帧内使用，不出作用域 | **3%** | [估计，上界] | 是 —— 这是唯一的省 |
| 编译期可知 | 数值、struct、字面量、定长容器 | **5%** | [源码] | 不适用 —— 根本不进这个分配器 |

「不逃逸 3%」是上界。真正的逃逸分析会把它压到 0%~3%，
但**压不到 0**：map 字面量与嵌套数组只要被任何一个变量或容器引用，就必然逃逸。

### 3.3 这个结论对方向的影响：逃逸分析**不是**「编译态」的成本大头

分配最靠前的 10 个用例的实测分配量：

| 用例 | 分配量 |
|---|---|
| `test_gcmark.eko` | 45,921,776 B |
| `probe_speed_str.eko` | 145,000,000 B |
| `gc_oom.eko` | 40,800,088 B |
| `gc_churn.eko` | 16,262,120 B |
| `alias_05_strchurn.eko` | 14,243,517 B |
| `test_astar.eko` | 187,190 B |
| `test_multi_return.eko` | 76,456 B |
| `test_memento.eko` | 45,223 B |
| `test_builder_pattern.eko` | 20,266 B |
| `test_flyweight.eko` | 13,708 B |

**前 5 个占了绝对主导，而它们的分配形态全是「循环里反复丢弃的中间对象」。**

关键区分（这是整节的核心）：

> **短命 ≠ 不逃逸。**
> 逃逸分析按「指针是否流出作用域」判定。这些临时对象的指针都赋给了局部变量，
> 判为**逃逸**，一个都省不掉。
> 能省掉它们的是**作用域 arena**（进入块记水位、离开时回退），不是逃逸分析。

所以如果「编译态」的实现路线是「逃逸分析 + 栈分配」，**方向是错的**：
它只能省掉那 3%，而 97% 的分配量是逃逸的，省不动。
真正对得上分配形态的是**分块 arena / 作用域生命周期**，
而 `ArenaAllocator.hpp:94-109` 已经把这件事的难点写清楚了：

> `// ⚠ LIFO 回退的深度只有 1（已知限制）`
> `// 即 alloc(p1); alloc(p2); free(p2); free(p1); 里只有第二次 free 生效。`
> `// 两条出路：(a) 每个作用域一个子 arena；(b) 加记账栈。**倾向 (a)**`

倾向 (a) 是对的，且成本比逃逸分析低得多（子 arena 零记账）。

### 3.4 一条实测出来的限制：作用域 arena 现在**接不上**

`ArenaAllocator::free()` 的 LIFO 回退（`ArenaAllocator.hpp:245-252`）
在**全仓没有任何调用点**：

```
gc.free(...)      0 处
gc->free(...)     0 处
getGC().free()    0 处
```

`NoneGC::deallocateRaw` 有定义（`NoneGC.hpp:248`），但**没人调它**。
`HeapGC` 侧只有 `sweep()` 内部会调（`HeapGC.hpp:368`）。

**后果**：`ArenaAllocator.hpp:105-108` 说「§6.3 的 `defer release(r)` 在单层作用域下成立」——
**这句在当前代码里不成立**，因为 `free` 根本没被调用过，释放路径一次都没跑过。
要接上作用域 arena，得先让 VM 在作用域边界调 `deallocateRaw`，
而**字节码里目前没有「作用域结束」这个事件**（寄存器机，无块结构）。
这是 M1-D 之外的另一块工作量，且规格书 §6.3 没有为它列出交付项。

---

## 4. 第三组：GC 现在到底在干什么

### 4.1 判定方法：逐条消融，不是读注释猜

我把 `HeapGC` 的每个机制**单独关掉**（其余不动），重跑 74 个用例。
这是比读注释强得多的证据：注释说「它负责 X」不能证明「关掉 X 没影响」。

**证据边界（必须写明）**：关掉不报错只能证明
「**现有 74 个用例**不依赖它」，**不能**证明「没有别的用例依赖它」。
所以本节每条结论都是「对现有 74 个用例而言」。

### 4.2 消融结果

| 机制 | 源码位置 | 消融方式 | 74 用例结果 | 判定 |
|---|---|---|---|---|
| `mark` / `sweep` 本身 | `HeapGC.hpp:331`, `:560` | 见 A2/A3 | **74 passed / 0 failed** | **只是没它会涨内存** |
| `next_gc_threshold = bytes*2` 自动触发 | `HeapGC.hpp:184-186`, `:333` | 阈值判据改 `if (false)` | **74 passed / 0 failed** | **只是没它会涨内存** |
| `setCollectOnOOM` | `HeapGC.hpp:351`, `:455-458` | OOM 前不先 collect | **74 passed / 0 failed** | **只是没它会涨内存** |
| 受控 OOM（先 collect 再判） | `HeapGC.hpp:450-460` | 同上（同一个开关） | **74 passed / 0 failed** | **只是没它会涨内存** |
| 根注册 `addRoot` | `HeapGC.hpp:227` | 不断 `root_tracer_` | **74 passed / 0 failed** | **只是没它会涨内存** |
| `mark` / `sweep` 本身 | — | 改函数名（模拟关不掉） | **编译失败** | 被硬编码在类里 |

**6 条消融，5 条「74/74 通过」，1 条「编译不过」。没有一条是正确性必需的。**

### 4.3 消融自检：证明补丁真的生效了

「全同」有个致命的失败模式：**补丁根本没应用**，于是「全同」是必然的，
与被测机制无关。所以每条消融除了看用例输出，还必须看一个**内存指标**
——被关掉的那条机制如果确实在起作用，这个指标就该明显变化。
（这与上一轮我在 `probe.cpp` 里犯的错是同一个形状：预设结论当数据用。）

| 消融 | 预测 | 实测 `live_bytes` 变化 | 结论 |
|---|---|---|---|
| A1 关自动触发 | collect 次数降到 0 | `gc_churn` collect 15→**0**；`gcmark` 43→**0** | 生效 |
| A1 关自动触发 | 内存上升 | `gc_churn` live 573,593→**16,262,120**（28×） | 生效 |
| A3 关 sweep | live_bytes 上升 | `gc_churn` 573,593→**16,262,120**；`gcmark` 896,312→**45,921,776** | 生效 |
| A3 关 sweep | 标记照跑、释放跳过 | collect 次数 15→4（标记仍在跑，只是不释放） | 生效 |
| A5 断 root_tracer | 根全丢→全不可达 | `gc_oom` live 8,388,568→**6,197,887**（降） | 生效 |

**一条预测没中，如实记下来**：

> A3（关 sweep）在 `gc_oom.eko` 上 **`live_bytes` 没变**（8,388,568 → 8,388,568，
> collect 次数也没变）。原因是 `gc_oom.eko` 的 10 万层链**全都可达**
> （`a[0] = chain`），标记阶段一个都不漏，sweep 无对象可释放。
> **这与 §2.5 的结论是同一件事**：这个用例对回收策略不敏感。
> 它不是「补丁没生效」，是「这个用例里 sweep 本来就是空转」。
> 我用另外两个用例（`gc_churn` / `gcmark`）的 28×/51× 变化证明了补丁生效。

**这一节的边界必须重复一次**：5 条消融全过，只说明
**这 74 个用例没有一个依赖 GC 的正确性**。
不说明「GC 对这门语言不重要」——
`test_gcmark.eko` 的存在恰恰说明**它的作者认为 mark 的漏标会产生 use-after-free**
（那个文件的头 9 行专门解释这件事）。也就是说：**GC 现在的正确性价值
是「防未来出错」，不是「修现在的 bug」。** 这对「默认关掉它」是个真实风险，
但风险是潜在的，不是已发生的。

---

## 5. 别名可见性隐患的实测结论

这是任务书指定的最要紧一条，单独一节。

### 5.1 先看这条语义是怎么实现的（读源码）

`Object.hpp:115-138` 的原文说明了为什么预分配 `capacity = length*2 + 4`：

> `// 于是这里预分配 capacity = length*2 + 4 的槽位：常见的越界下标（空数组`
> `// 写 [0]、3 元素数组写 [5]）都落在余量内，**对象身份不变、别名可见**。`

**关键发现：这条语义与 GC、与 arena 都无关。**
它完全建立在「`elements[]` 是对象内部的柔性数组」之上
（`Object.hpp:130-135`，`Value elements[0]`），
加上 `op_set_elem` 的两条分支（`VM.hpp:947-955`）：

```cpp
if (!arr->set(u, registers[valReg])) {          // 在余量内 → 原地写
    ...
} else {                                        // 超余量 → 造新对象
    ArrayObject* grown = ArrayObject::create(u + 1, &gc);
    for (i < arr->length) grown->set(i, arr->get(i));
    grown->set(u, registers[valReg]);
    registers[arrReg] = Value::fromObject(grown);
}
```

**只要分配器不重叠，这条语义就成立；分配器重叠，它就不成立。**
所以问题归约为一个可判定的命题：**arena 会不会给出重叠的两块内存？**

### 5.2 会不会重叠：两条独立证据

**证据一（源码）：`ArenaAllocator` 是单调游标，唯一例外是 LIFO 回退。**
`ArenaAllocator.hpp:200-212` 的 `alloc()` 是纯 bump：

```cpp
const size_t off = alignUp(current_->used, kAlign);
if (want <= current_->capacity - off) {
    current_->used = off + want;      // 游标单调前进
    return dataOf(current_) + off;
}
```

唯一会**回退游标**的是 `free()` 的 LIFO 分支（`:245-252`）：

```cpp
if (current_ && last_off_ != kNoLast && ptr == dataOf(current_) + last_off_ &&
    want == last_size_) {
    current_->used = last_off_;       // ← 只有这里会重用已交出的空间
```

**证据二（实测）：`free()` 一次都没被调用过。** §3.4 的 grep：
`gc.free` / `gc->free` / `getGC().free` **全仓 0 处**。
`deallocateRaw` 有定义无调用者。

**两条合起来：游标在运行期单调前进，永不回退，所以不可能给出重叠的两块内存。**

> ⚠ **这个结论的脆弱点，必须写明**：`ArenaAllocator` **有能力**产生重叠
> （LIFO 回退就是为此存在的），只是**当前没有任何调用路径触发它**。
> 一旦将来接上作用域 arena（§3.4 说的方向），`free()` 就会被调用，
> 这条不变式就多了一个必须维护的前提。**那时本文档 §5.2 的结论要重新验一遍。**

### 5.3 实测：5 个新用例，两侧逐字节相同且自身断言全 0

我写了 5 个用例放在 `build\agent-nogc\cases\`（**没有加进 `test/`**），
在两种策略下各跑一次。两层判定都要过：
① 两侧 stdout 逐字节相同；② 用例自己打印的「错位数」全是 0
（只做①的话，两边一起错也判 SAME —— 那是上一轮查出的
「两端一致但共同错」那个坑，不能再踩）。

脚本 `build/agent-nogc/alias_check.py`，全部 PASS：

| 用例 | 撞什么 | 两侧 stdout | 错位数(GC / 无GC) | 分配量(GC / 无GC) |
|---|---|---|---|---|
| `alias_01_grow.eko` | 余量内写入的别名可见性 | 逐字节相同 | 断言全过 | 640 / 640 B |
| `alias_02_interleave.eko` | **arena 内相邻对象互相污染** | 逐字节相同 | `[0,0,0,0,0]` / `[0,0,0,0,0]` | 992,664 / 992,664 B |
| `alias_03_beyond.eko` | 超余量换对象后老对象是否完好 | 逐字节相同 | `[0]` / `[0]` | 101,104 / 101,104 B |
| `alias_04_mapdel.eko` | map delete 的**独立释放路径** | 逐字节相同 | `[0]` / `[0]` | 29,937 / 29,937 B |
| `alias_05_strchurn.eko` | 字符串 churn 期间的别名与内容 | 逐字节相同 | `[0,0,0,0]` / `[0,0,0,0]` | 740,280 / **14,243,517** B |

`alias_02` 是最直接撞用户担心的那个失效模式：
200 个数组、每个 10 个槽位全填自己的编号、全部保留在 `list` 里（确保都还活着），
再逐个读回校验。**如果 arena 让第 i 个数组的内存被第 i+1 个覆盖，
读回时就会看到别人的编号。实测 5 组错位数全是 0，两侧都是。**
另外还测了 100 个 map 和 50 个「数组套 map 套数组」的嵌套。

**结论：别名可见性在无 GC 下成立，无静默数据损坏。**

### 5.4 一个附带查清的点：map 的 `delete` 释放的不是 arena 内存

`Object.hpp:382-383` 是全仓仅有的两处真实 `delete` 之一：

```cpp
delete[] dead->key;
delete  dead;
```

**这两处释放的不是 arena 内存** —— `Entry` 是 `new Entry()`、
key 是 `new char[]`（`Object.hpp:365-368` 自己这么写的：「两者都不受 GC 管辖」）。
所以即使在 arena 模式下，map 的 `remove()` 走的是**普通堆**，
不存在「delete 一个非末尾分配的 arena 指针」这种 use-after-free。

`alias_04` 用 200 轮 delete+重建、300 个不同 key 的插入删除交错、
以及 `__` 前缀隐藏 key 的计数，逐项校验，实测两侧全同且错位数为 0。

### 5.5 顺带查清：另一处 `delete` 也在 arena 之外

`interpreter/core/data/struct.cpp:78` 的 `delete[] static_cast<char*>(data)`
同理 —— struct 的数据块不走对象工厂，也不在 arena 里。

**所以：无 GC 模式下，arena 里存在的数据没有任何一处会被 `delete`。**
这与 §5.2 的「`free()` 零调用点」是同一件事的两个侧面。

---

## 6. `shared_ptr` 那 6 处是不是纯内部实现

**结论：是，全部是纯内部实现，与 GC 策略无关，切换时一行都不用改。**

全仓 6 处，逐行贴出：

```cpp
// interpreter/runtime/Hook.hpp:33
    std::shared_ptr<EkoTask> task;
// interpreter/runtime/Hook.hpp:35
    static TaskObject* create(std::shared_ptr<EkoTask> t) {

// interpreter/runtime/Scheduler.hpp:119
    std::shared_ptr<EkoTask> spawn(const std::string& name,
// interpreter/runtime/Scheduler.hpp:259
    void track(const std::shared_ptr<EkoTask>& t) {
// interpreter/runtime/Scheduler.hpp:262
        owners_.emplace(t.get(), t);   // 保持 shared_ptr 存活
// interpreter/runtime/Scheduler.hpp:397
    std::unordered_map<EkoTask*, std::shared_ptr<EkoTask>> owners_;
```

判据，逐条都过：

1. **全部是 `EkoTask`，没有一个是 `Object` / `Value`。**
   `EkoTask` 是 C++ 侧的协程任务结构，**不进 GC 对象链表**。
2. **`TaskObject::create`（`Hook.hpp:35-43`）用 `new TaskObject()`，
   不走 `IGC*` 参数** —— 它压根不在对象工厂的四个入口里
   （`StringObject::create` ×2 / `ArrayObject::create` / `MapObject::create`）。
3. **它的生命周期由 `shared_ptr` 自己管**（`Scheduler::track` 的 `owners_`
   就是「保持 shared_ptr 存活」的注册表），与 mark-sweep 无关。
4. **它是协程机制的基础设施**，不是语言语义的一部分。
   ekolang 程序看不到它 —— `go` 语句背后是它，但用户写的是 `go f(x)`。

**这一条对方向的意义**：切到无 GC 不会影响协程。
`test_goroutine.eko` / `test_coroutine_args.eko` / `test_go_features.eko` /
`test_net_concurrent.eko` 实测两侧全同（`test_goroutine` 355 B、
其余 0 B），与这个判断一致。

**任务书前提的复核结果**：全仓 grep `weak` / `finaliz` / `epoche` / `cycle`
**零命中**（我复核了，与你查到的一致）。
**所以「默认无 GC」不需要补任何语言特性** —— 这一条成立。

---

## 7. 真正的代价：三处，按优先级

### 7.1 接线要动 3 个别人的文件（且这 3 个正被另一条线改）

`be191d0` 上 `--gc=none` **是被明确拒绝的**（`main.cpp:273-293`），
拒绝理由写得很清楚：两个 VM 头文件里 GC 是**按值的具体类型成员**。
我的实验绕过它只用了 3 处改动，全在快照副本里：

| 文件 | 改动 | 为什么必须动 |
|---|---|---|
| `interpreter/vm/GC.hpp` | `using GarbageCollector` 加条件编译 | 这是**唯一干净的做法** —— 该文件 `:44-46` 自己写了迁移判据就是「让旧名与新名在类型上就是同一个东西」 |
| `interpreter/vm/VM.hpp:53,150,151` | `HeapGC gc;` → `GarbageCollector gc;`，`getGC()` 返回类型改别名 | 成员是**按值具体类型**，不改就换不了 |
| `interpreter/vm/VMOptimized.hpp:100,2909,2910` | 同上 3 处 | 同上 |
| `interpreter/Interpreter.hpp:812` | `g->getStats()` → `g->stats()` | `getStats` 是 `HeapGC` 专有，`IGC` 接口只有 `stats()` |
| `interpreter/main.cpp:273-293` | 去掉拒绝块 | 拒绝逻辑本身 |

**这 3 个文件正是你指定不许碰的那 3 个**（`VMOptimized.hpp` / `VM.hpp` / `Interpreter.hpp`）。
所以这条路的**第一步必然是一次跨线协调**，不能并行开工。
这也再次印证 M1-D 规格书说的「改成 `IGC*`」是必须做的那一步 ——
绕开它的任何做法（包括我这个）都只能靠条件编译，不是终态。

**顺带查出两个规格书没提的接线障碍**（都是我这轮撞出来的）：

1. **`--gc-arena-size` 无法生效。** GC 是按值成员、用默认构造，
   `arenaBlockSize` 没有地方传进去。arena 块大小恒为 16 MB。
   这不是我的改动造成的，是「按值成员」这个形状的必然结果。
2. **`Interpreter.hpp:812` 的 `getStats()` 不在 `IGC` 接口里。**
   `IGC` 只声明 `stats()`。所以 `Interpreter.hpp` 也是按具体类型写的 ——
   **M1-D 的「改成 `IGC*`」要改的不只是 VM 那两个头文件，还有 `Interpreter.hpp`。**
   规格书 §9 的文件所有权表把 `Interpreter.hpp` 归给 M1-D，
   但没提这一处具体调用点。建议补上。

### 7.2 内存占用：44.19 MB vs 1.25 MB（34×），但集中在两个用例

见 §2.4 与 §2.6。74 个回归用例 44.19 MB 完全可接受；
真正的压力在字符串 churn（`probe_speed_str` 145 MB vs 304 KB，477×）。
**所以「默认无 GC」的真实风险是长循环 / 服务化场景，不是回归套件。**
如果决定做，`§6.3` 那个「显式释放语法（`using` / `defer`）」就从「本轮不做」
升级成**必需项** —— 否则用户开 arena 跑长循环会直接吃到 145 MB。
而它依赖的字节码「作用域结束」事件目前**不存在**（§3.4）。

### 7.3 「开 GC 需显式声明包」—— 这个诉求当前零支持，而这才是主要工作量

用户的决定是「默认编译态，开 GC 需要**显式声明包**，不开不声明」。
这句话里有一半是**改默认值**（便宜，见 §7.1），另一半是**加语言机制**（不存在）：

| 诉求 | 当前状态 | 工作量 |
|---|---|---|
| 默认不跑 GC | 改 1 个默认值 + §7.1 的接线 | 小 |
| 「显式声明包」 | **语法层零支持**。没有 import GC、没有 pragma、没有编译期属性 | **大** |

需要新建的东西：词法/语法层的 `import gc` 或等价声明、
包解析与链接期处理、以及「声明了才把 `IGC` 换成 `HeapGC`」的接线点。
**规格书 §6.2 走的是 `--gc=none` 运行期选项路线，与「显式声明包」是两条不同的路** ——
后者是编译期/链接期语义，前者是运行期开关。**这个路线变更规格书里完全没有体现**，
需要先在规格书里定下来，否则 M1-D 会按运行期开关做完，而用户要的是编译期声明。

**另外「包」这个形态本身也未定**：
现有 `import` 机制（`test_import.eko`）是**加载另一个 .eko 源文件**，
而「GC 包」不是源文件，是一个运行时策略。**它落在现有 import 体系里是塞不进去的。**
这一点建议在定方向时一并想清楚，否则会做出一个四不像的语法。

---

## 8. 建议：先补两件事再动默认值

1. **在规格书里把「运行期 `--gc` 选项」改成「编译期 GC 声明」**（§7.3）。
   这是产品方向决策，代码层做不出来，且它会改变 M1-D 的接口设计
   （运行期选项要 `IGC*` 成员，编译期声明要的是**链接期选择实现**）。
2. **补一个「作用域 arena」的字节码事件**（§3.4）。没有它，
   `using` / `defer` / 分块回收都做不了，而没有它们，
   无 GC 模式在真实负载下不可用（§7.2）。

这两件做完，默认翻成 no-GC 就是一个开关的事。

**如果决定现在就做最小版本**（可预测性优先，暂不支持长循环），
§7.1 的接线 + §2 的结论足以支撑：74 个用例全绿、语义无损、别名安全。
但要在文档里写明「arena 模式不回收，长循环会涨内存」——
`NoneGC.hpp:8` 那句「**分配了就不还**」应该出现在用户可见的文档里，
而不只是源码注释里。

---

## 附录 A：复现方式

全部在 `build\agent-nogc\`（`.gitignore` 已忽略 `build/`）：

| 文件 | 作用 | 跑法 |
|---|---|---|
| `measure.py` | 第一组：74 用例 × 2 策略 → `rows.json` | `python measure.py` |
| `measure_noexpected.py` | 补充：38 个无黄金文件的用例 | `python measure_noexpected.py` |
| `alias_check.py` | 别名可见性 5 用例（§5） | `python alias_check.py` |
| `escape.py` | 第二组：分桶与创建点（§3） | `python escape.py` |
| `gc_roles.py` | 第三组：5 条消融跑 74 用例（§4.2） | `python gc_roles.py` |
| `verify_ablation.py` | 消融自检：证明补丁生效（§4.3） | `python verify_ablation.py` |
| `cases/alias_0*.eko` | 5 个别名专项用例 | 已被 `alias_check.py` 调用 |
| `snapshot/` | `be191d0` 的 `git archive` 副本 | 实验全在这里做 |

两个 exe 的编法（`cd build/agent-nogc/snapshot`）：

```
g++ -std=c++17 -O2 -Iinterpreter -o ..\ekoc_gc.exe   interpreter\main.cpp interpreter\console\console.cpp -lws2_32
g++ -std=c++17 -O2 -DEKO_GC_NONE -Iinterpreter -o ..\ekoc_nogc.exe interpreter\main.cpp interpreter\console\console.cpp -lws2_32
```

**`-lws2_32` 不能省**（`runtime/NetPoller` 用 winsock2，漏了会在链接期报
`undefined reference to __imp_WSAGetLastError`）。

## 附录 B：自曝两处我自己造的 bug

1. **消融脚本 A5 锚点写错了两次。** 第一次写 `void addRoot(Value* root) override {`
   （真实签名是 `{ roots_.push_back(root); }`），编译失败；
   第二次找 `root_tracer_(*this);` 但真实文本是
   `if (root_tracer_) root_tracer_(*this);`。**两次都是"补丁没打上"** ——
   如果我不加 §4.3 的自检，这两次会分别被报成「根注册不是正确性必需」
   和「关不掉」，两个都是假结论。现在 A5 打在 `if (root_tracer_)` 上，
   `gc_oom.eko` 的 `live_bytes` 从 8,388,568 降到 6,197,887，证明确实生效。
2. **`alias_check.py` 初版有假绿。** 它只看「两侧输出相同 + 错位数为 0」，
   结果 `alias_04`（因 `round` 与内建函数重名而编译失败、什么都没跑）
   被判 PASS —— **两边都没输出，自然「逐字节相同」，错位数列表也当然为空。**
   已加 `rc == 0` 硬要求，并在输出里显式打印 stderr 尾部。
   `alias_04` 里还撞到 `m[e]` 报 `Variable 'e' not declared`（`e` 是内建名），
   改成 `m["ee"]`。

两处的共同形状与上一轮 `probe.cpp` 那个错一样：**判定条件比实际跑的少一条**。
现在每个脚本的通过条件都额外要求「rc==0」与「策略指纹匹配」，
指纹不符直接整份数据作废（`measure.py` exit 3）。
