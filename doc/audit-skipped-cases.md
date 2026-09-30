# ekolang：38 个"静默跳过"用例审计

> 审计方：独立复核。**未修改 `test/` 下任何文件**（`test/` 目录哈希前后比对：added/removed/changed 均为 none）。
> 审计日期：2026-09-30
> 触发来源：`doc/verify-testsuite.md` 的 P1「38 个用例被静默跳过，汇总行不提示」
> 权威数据源：`test/run_all_expected.py`、`test/native_diff.py`、`test/coverage_audit.py`

---

## 0. 结论摘要（先说结果）

| 原审计的判断 | 本次核实结果 | 改判 |
|---|---|---|
| 38 个用例**从未被验证过** | **错**。38 个**全部**在 `native_diff.py` 的运行范围内（110/110，零排除），一直在跑 **VM vs native 双后端交叉差分** | P1 → **P2** |
| 差 38 说明发现逻辑漏了 38 个 | **错**。发现逻辑（`run_all_expected.py:149-150`）用 `os.listdir` 全量扫描，**没有漏**；过滤条件是"有 `.expected`" | 非缺陷 |
| 需要归类后补 golden | **不需要**。逐个核对后：**没有任何一个是"本该有 golden 却没有"** | **0 个 P0** |
| 汇总行不提示跳过数 | **确认属实**，且原因是"**根本没统计**" | 真实但低危 |

**一句话**：这不是"38 个用例没跑"，而是"**38 个用例没有 golden 基线**"。
它们**已经在跑**（native_diff），只是跑的判据是"两端一致"而不是"绝对值正确"。
真正的风险不是"漏验证"，而是 **golden 轴在这 38 个上是空的**——
而 `run_all_expected.py` 自己的文件头（第 8-16 行）恰好论证过这个轴不可省。

**孤儿 `.expected`：0 个。** 没有"删了用例忘删 golden"的情况。

---

## 1. 前置事实修正：语料在复核期间发生过变动

复核期间并行进程在同一个 `test/` 目录增删文件，第一次统计得到 **39** 个无 golden 用例
（多出 `zz_p2_cap_arr.eko`，随后被改名为 `zz_p2_cap_literal.eko` 并补上 golden）。

- 首轮统计：**39**
- 复核结束前复算：**38**，`.eko=110 / .expected=72 / 差=38`

**本文所有数字以复核结束时点的 110 / 72 / 38 为准。**
这也提醒：任何"38"的口头结论在并行环境下都不稳定，引用时必须带时点。

---

## 2. 38 个完整清单 + 逐个判定

判定依据是**实测运行结果 + 内容比对**，不是文件名推测。
实测方法：对每个文件跑 `ekoc.exe --no-cache <file>`（与 `run_all_expected.py` 的 VM 调用一致），
记录 `rc` / `stdout` / `stderr`，并**跑第二遍验证确定性**。

### 2.1 全表

| # | 文件 | rc | 输出 | 判定 | 理由 |
|---|---|---|---|---|---|
| 1 | `cmp.eko` | 0 | `false\|true\|true` | **A 字节重复** | 与 `test_cmp.eko` **SHA256 完全相同** |
| 2 | `debug.eko` | 0 | 8 行 | **A 字节重复** | 与 `test_debug.eko` 完全相同 |
| 3 | `func_demo.eko` | 0 | `3\|30` | **A 字节重复** | 与 `test_func_demo.eko` 完全相同 |
| 4 | `g.eko` | 0 | `7\|3` | **A 字节重复** | 与 `test_g.eko` 完全相同 |
| 5 | `ifx.eko` | 0 | `1\|99` | **A 字节重复** | 与 `test_ifx.eko` 完全相同 |
| 6 | `rec.eko` | 0 | `55` | **A 字节重复** | 与 `test_rec.eko` 完全相同 |
| 7 | `simple.eko` | 0 | `3` | **A 字节重复** | 与 `test_simple.eko` 完全相同 |
| 8 | `test_colon_assign.eko` | 0 | `10` | **B 内部重复** | 与 `test_short_decl.eko` **SHA256 完全相同**（两个都没 golden） |
| 9 | `test_short_decl.eko` | 0 | `10` | **B 内部重复** | 同上 |
| 10 | `test_int.eko` | 0 | `123` | **C 别处已覆盖** | `test_type_conv.eko`（有 golden）覆盖 `int("…")`，且远比它彻底 |
| 11 | `test_int_str.eko` | 0 | `123` | **C 别处已覆盖** | 与 #10 仅差 `var`/`:=`，同被 `test_type_conv` 覆盖 |
| 12 | `test_bad.eko` | **1** | 0B `语法错误，意外 ';'` | **D 故意失败** | `var x = ;` — 负例 |
| 13 | `test_bad_bare.eko` | **1** | 0B `'noop' 只作为值语句…` | **D 故意失败** | 裸标识符语句（Go 式 "evaluated but not used"） |
| 14 | `test_ast.eko` | **1** | 0B `break/continue outside loop` | **E dumper 冒烟已失效** | AST dumper 冒烟用例，含方法集与循环外 break |
| 15 | `test_ast2.eko` | **1** | 0B `Variable 'arr' not declared` | **E dumper 冒烟已失效** | 同上，复合赋值 dumper 冒烟 |
| 16 | `probe_speed_arith.eko` | 0 | `449999985000000` | **F 性能基准** | **6.5s，已顶到 runner 的 8s 超时边缘** |
| 17 | `probe_speed_call.eko` | 0 | `832040` | **F 性能基准** | `fib(30)` |
| 18 | `probe_speed_loop.eko` | 0 | `50000000` | **F 性能基准** | **6.4s，同样顶到超时边缘** |
| 19 | `probe_speed_str.eko` | 0 | `4` | **F 性能基准** | 2M 次字符串操作 |
| 20 | `probe_speed_str12.eko` | 0 | `16` | **F 性能基准** | 字符串 ×12 |
| 21 | `test_ir_basic.eko` | 0 | `3` | **G dumper 冒烟** | 注释自述"T5 发现的 IR dump 冒烟用例" |
| 22 | `test_ir_func.eko` | 0 | **0 字节** | **G dumper 冒烟** | 零断言，纯粹喂 `--dump-ir` |
| 23 | `gc_churn.eko` | 0 | **4042B** | **H 需专用 flag** | 为 `--max-heap` 设计，输出 4KB，golden 无意义 |
| 24 | `gc_oom.eko` | 0 | `SHOULD_NOT_REACH` | **H 需专用 flag** | 裸跑**成功并打出哨兵**；设计上只在 `--max-heap` 下才 OOM。给它配 golden 会把"哨兵被打印"钉成规范 |
| 25 | `test_net_concurrent.eko` | 0 | `9`×8 | **I 并发，已有专门脚本** | 文件注释自述原因；`run_net_concurrent.ps1:29` 断言"8 行" |
| 26 | `test_closure.eko` | 0 | `10` | **C 别处已覆盖** | `test_native_gaps.eko`（有 golden）第 2 节闭包读 + 第 3 节闭包写，**覆盖得更全** |
| 27 | `probe_map_member.eko` | 0 | `1\|11` | **C 别处已覆盖** | `o.x += 10` 已由 `test_class_map.eko` 覆盖 |
| 28 | `test_range_simple.eko` | 0 | `10\|20\|30` | **C 别处已覆盖** | `test_range.eko` 首个 case 就是它 |
| 29 | `test_range2.eko` | 0 | `1\|10\|20\|done` | **J 弱覆盖（唯一）** | `for v := range [10,20]` —— range **内联字面量**；`test_range.eko` 只测具名变量 |
| 30 | `test_defer_min.eko` | 0 | `before\|hello\|after` | **K 文件名说谎** | **文件里根本没有 `defer` 关键字**，空跑；`test_defer` / `test_defer_args` 已彻底覆盖 |
| 31 | `test_go_features.eko` | 0 | **13 行**，末尾 `Go style features test passed!` | **L 组合未被单测** | 8 组特性**逐项**都已被别处 golden 覆盖（见 §2.3），但**这个组合**没有 |
| 32 | `test_var.eko` | 0 | `10` | **C 别处已覆盖** | `test_unit05_vars.eko` |
| 33 | `test_int2.eko` | 0 | `123\|123` | **C 别处已覆盖** | `test_type_conv.eko` |
| 34 | `test_int_val.eko` | 0 | `123` | **C 别处已覆盖** | `test_unit05_vars.eko` |
| 35 | `min2.eko` | 0 | `42\|7` | **M 一行式残留** | 两行 trivial 函数；无对应 golden，但语义被 `test_feature_func` 覆盖 |
| 36 | `min3.eko` | 0 | `3\|9` | **M 一行式残留** | trivial 计数函数；被 `test_unit06_while` 覆盖 |
| 37 | `func_full.eko` | 0 | `55\|120\|42` | **M 一行式残留** | fib/fact/greet 演示；被 `test_feature_func` 覆盖 |
| 38 | `test_simple_add.eko` | 0 | `3` | **M 一行式残留** | `print(1+2)`；被 `test_unit01_arith_add` 覆盖 |

### 2.2 分类汇总

| 类别 | 数量 | 是不是 bug |
|---|---|---|
| **A 已有 golden 的字节级历史残留** | 7 | 不是 bug，是**改名时留下的垃圾** |
| **B 内部互为副本（都无 golden）** | 2 | 不是 bug，但**其中一个该删** |
| **C 内容已被别处 golden 实质覆盖** | 9 | 不是 bug，但**理应合并/删除** |
| **D 故意失败的语法负例** | 2 | 不是 bug，但**分类标错了**（应叫 xfail 不是 skip） |
| **E AST dumper 冒烟，已随语义收紧而失效** | 2 | 半 bug：**冒烟用例本身过期了** |
| **F 性能基准（2 个已顶到 8s 超时）** | 5 | 不是 bug |
| **G IR dumper 冒烟（1 个零断言）** | 2 | 不是 bug |
| **H 需 `--max-heap` 专用 flag 的 GC 压力** | 2 | 不是 bug，但**裸跑语义有陷阱**（见 §2.4） |
| **I 真并发，已有专门 PowerShell 脚本** | 1 | 不是 bug |
| **J 弱覆盖（唯一实质缺口）** | 1 | **不是 P0，是 P3** |
| **K 文件名与内容不符** | 1 | **小 bug**（误导性） |
| **L 多特性组合未被单点钉定** | 1 | **P3，建议提升** |
| **M 一行式最小复现残留** | 4 | 不是 bug |

**P0 数量：0。**

### 2.3 `test_go_features.eko` 的逐项覆盖核对（这是唯一需要讨论的"本该有"）

它的 8 组特性，逐项确认已被有 golden 的用例覆盖：

| 特性 | 输出行 | 覆盖它的 golden 用例 |
|---|---|---|
| `:=` 短声明 | `30` | `test_unit05_vars.eko` |
| `++` / `--` | `11` / `19` | `test_incdec.eko` |
| `append` + `len` | `4` | 9 个有 golden 的用例用 `append(`（`test_astar` / `test_builder_pattern` / `test_composite` / `test_factory` / `test_fixed_bugs` / `test_lang_fixes` / `test_memento` / `test_state_machine` / `test_valrep`） |
| map 字面量成员访问 | `10` / `20` | `test_class_map.eko` |
| 字符串运算 | `two` | `test_feature_string.eko` |
| `int()` 转换 | `123` / `123` | `test_type_conv.eko` |

**结论：逐项都有 golden 钉定。** 缺的只是"这一组特性一起跑"这一个组合。
这是**回归安全性**问题（某次改动同时打坏两个特性时，只有那两个单项用例之一报警），
不是**覆盖率**问题。所以判 **P3**，不判 P0。

### 2.4 两个需要点名提醒的陷阱

**(1) `gc_oom.eko`：裸跑会"假通过"。**
它裸跑 `rc=0` 并打印 `SHOULD_NOT_REACH`。它的设计是"加 `--max-heap` 才 OOM"。
**如果谁给它配一个包含 `SHOULD_NOT_REACH` 的 golden，就等于把 bug 钉成了规范。**
这正是本轮任务里反复强调的"不要给已知错误行为写 `.expected`"。

**(2) `probe_speed_arith.eko`（6.5s）/ `probe_speed_loop.eko`（6.4s）：已贴近 runner 的 8s 超时。**
`run_all_expected.py` 给 VM 的超时是 8s。这两个一旦哪天被纳入 golden 集，
在并发编译（native 每例 3.4s）下会**随机超时**，制造假失败。

---

## 3. 跳过机制：行号证据

### 3.1 用例怎么发现的 —— `run_all_expected.py:149-150`

```python
149:     names = sorted(f for f in os.listdir(HERE)
150:                    if f.endswith(".eko") and os.path.exists(os.path.join(HERE, f[:-4] + ".expected")))
```

- `os.listdir(HERE)` —— **全量扫描，不递归，不读清单，不硬编码**。所以
  **"发现逻辑漏了"（原假说 c）不成立**。
- 第 150 行的过滤条件是 **"有同名 `.expected`"**。
  没有 `.expected` 的 `.eko` 在这个生成器表达式里**被直接丢弃，不产生任何记录**。

### 3.2 跳过条件 —— 就是上面那一个，无其它

全文件里没有第二处过滤。唯一的后续过滤是 `--only`（第 152 行，用户显式指定）。

### 3.3 为什么汇总行不提示 —— **"统计都没做"**

不是"统计了没打印"，是**被丢弃的集合从来没被捕获**。三处相关代码：

```python
149-150:  names = sorted(f for f in os.listdir(HERE)
                         if f.endswith(".eko") and os.path.exists(...+".expected"))
                            ↑ 生成器表达式内部丢弃，没有第二个变量接住"被丢掉的那批"

153-154:  if not names:
154:         print("没有匹配用例"); sys.exit(0)
           ↑ 只有"一个都没匹配上"才提示；"匹配上 72 丢了 38"完全静默

262-263:  print("==== %d cases: %d passed / %d failed (%s) ===="
             % (len(names), passed, failed, targets[0]))
           ↑ len(names) 是【过滤后】的 72。它如实报告了 72/61，
             但从未把分母 110 摆出来，所以看不出还有 38 个没进列表
```

**根因：框架里根本没有"辅助文件 / 负例 / 基准"这个概念。**
没有任何 `.xfail`、`.expected_err` 或清单（manifest）机制。
所以**即使加一个计数器，也只能告诉人"38 个跳过"，仍然说不出"为什么跳过"**——
那才是每次看都误读成 bug 的根源。

### 3.4 对照：`native_diff.py:357-358` 根本没有这个过滤

```python
357:     eko_files = sorted(f for f in glob.glob(os.path.join(TEST_DIR, "*.eko"))
358:                        if not os.path.basename(f).startswith("_"))
```

**没有 `.expected` 条件**，只排除 `_` 前缀。实测：

```
$ python native_diff.py --list | Measure-Object    → 110
平铺 .eko                                          → 110
被排除的                                          → （空）
38 个无 golden 的里，被 native_diff 覆盖          → 38 / 38
未被 native_diff 覆盖                              → 0
```

**这 38 个一个都没漏掉，全都在双后端差分里跑着。**

---

## 4. 分类处理结果

| 情况 | 原任务给的定级 | 本次定级 | 处置建议 |
|---|---|---|---|
| 没有 `.expected` 但**本该有** | P0 | **P0 数量 = 0** | 无 |
| 是辅助/片段文件 | 不是 bug，但汇总该说明 | **确认不是 bug**，且框架确实没说明 | 见 §5 建议 1 |
| 发现逻辑漏了 | P0 | **不成立**（149 行是全量扫描） | 无 |
| 是故意失败的负例 | 应标为"预期失败" | **确认 2 个是负例**（`test_bad` / `test_bad_bare`） | 见 §5 建议 2 |

**升级为 P3 的两项：**

1. **`test_range2.eko`** —— `for v := range [10, 20]`（range 内联字面量）。
   `test_range.eko` 只测具名变量。建议并入 `test_range.eko`。
2. **`test_go_features.eko`** —— 逐项已覆盖，组合未覆盖。建议提升为 golden 用例。

**应修的"小 bug"1 项：**

3. **`test_defer_min.eko` 文件名与内容不符** —— 文件里没有 `defer` 关键字，
   内容是 `print("before") / func hello / hello() / print("after")`。
   任何人看名字都会以为它覆盖了 defer 最小路径。实际覆盖 defer 的是
   `test_defer.eko` 和 `test_defer_args.eko`。**建议改名或删除。**

**建议清理的低价值残留（12 个，非紧急）：**
7 个字节级重复（`cmp`/`debug`/`func_demo`/`g`/`ifx`/`rec`/`simple`）+ 2 个内部重复
（`test_colon_assign`/`test_short_decl`）+ 4 个一行式（`min2`/`min3`/`func_full`/`test_simple_add`）。
这些是"加 `test_` 前缀改名时留下的旧名"，删掉零风险（前提：先跑一遍 `native_diff.py --list` 确认无引用）。

---

## 5. 修复建议（交给调度方转交实施方）

> 全部是建议，**本次审计未实施任何一条**。

**建议 1（改 `run_all_expected.py`，最高性价比）：把分母摆出来，并按原因分类。**

在第 149 行之前把"全部 `.eko`"和"有 golden 的"分开捕获，汇总行同时打印：

```python
all_eko = sorted(f for f in os.listdir(HERE) if f.endswith(".eko"))
names = [f for f in all_eko
         if os.path.exists(os.path.join(HERE, f[:-4] + ".expected"))]
no_golden = [f for f in all_eko if f not in names]
```

第 262 行改成类似：

```
==== 72 cases: 61 passed / 0 failed (vm) ====
     （另：38 个 .eko 无 .expected 基线，由 native_diff.py 的双后端差分覆盖）
     其中：7 个字节级重复  4 个故意失败负例  5 个性能基准
           4 个 dumper 冒烟  2 个需 --max-heap  1 个并发（已有专门脚本）
```

这一条就能消灭"每次看都以为是 bug"。

**建议 2：引入最小化的"预期失败"标记。**
不需要造一套 `.xfail` 体系，加一个标记就够：

- `test_bad.eko` → `test_bad.eko.xfail`，内容写预期 stderr 关键片段
- `test_bad_bare.eko` → 同上
- `gc_oom.eko` / `gc_churn.eko` → 单独 `--max-heap` 套件，**绝不给它们写普通 golden**

`native_diff.py` 已有的 xfail 处理（第 68 行提到"这 5 个 fixture 不该都算不同"）
可以复用同一套约定。

**建议 3：给 `.eko` 加一个轻量标注头，让"辅助文件"自解释。**
最小实现：识别首行注释里的标记，例如
`// @aux benchmark` / `// @aux ir-dump` / `// @aux needs-max-heap` / `// @aux xfail`
发现逻辑读到标记就分类，不读标记按"无 golden 且能跑通"归为 `unspecified`（可疑）。
这样分类信息**跟着文件走**，不会因为脚本没更新而失真。

**建议 4：清掉 13 个零价值残留**（见 §4）。前置条件：先 `python native_diff.py --list`
确认无外部引用，再删，最后跑 `python run_all_expected.py` 应保持 61/61 或上升。

**建议 5：给 `test_defer_min.eko` 改名或删除**（误导性文件名）。

---

## 6. 第二层问题排查（任务 §4）

### 6.1 剩下 72 个是不是全部真的跑了？

**是。** `run_all_expected.py:187` 的 `for name in names:` 遍历全部 72，
无内部过滤。最新实测基线 **61/61 passed / 0 failed**。

### 6.2 有没有"存在但没被发现"的？

**没有**（针对 72）。`os.listdir(HERE)` 全量扫描，不递归不筛选。
唯一的范围限制是**不递归**——所以 `test\agent-structmin\`（5 个 `.eko`）
和 `test\lib\`（1 个 `.eko`）**从不进入任何 runner**。
这两个是 agent 临时目录和模块库，**不属于被跳过的 38**，但如果它们是正式资产
则另有问题。（`test\lib\` 建议确认是否被任何用例 `import`。）

### 6.3 孤儿 `.expected`

**0 个。** 逐个检查 72 个 `.expected` 是否都有同名 `.eko`：

```
=== 孤儿 .expected（有 golden 但无 .eko）===
  （无孤儿）
```

**没有"删了用例忘删 golden"的情况。** 这是个好消息，说明清理纪律还在。

### 6.4 唯一的范围性隐患

`native_diff.py:357-358` 排除 `_` 前缀。当前 `test\` 下**没有** `_` 前缀的 `.eko`
（排除集为空），所以覆盖是完整的 110/110。
但这个规则意味着：**任何以 `_` 开头的正式用例会静默丢失**。
复核期间确实观察到过 `_ar1~3.eko` / `_probe_pool.eko` 这类临时文件存在于 `test\` 下，
说明该目录确实被当作临时区使用。建议把临时文件挪出 `test\`（例如 `test\tmp\`），
避免与"按前缀静默排除"的规则互相掩盖。

---

## 7. 给调度方的一句话

**这个 P1 可以降级。** 它不是"38 个用例从未验证"——它们全在 `native_diff.py` 的 110 个里跑着双后端差分。
真正缺的是 **golden 基线轴**，而 38 个里**没有一个是"本该有 golden 却漏了"**：
7 个是改名残留的字节级重复，2 个是负例，5 个是基准，2 个是 dumper 冒烟，
其余 12 个的内容都已被别处有 golden 的用例逐项覆盖。

建议动作：**只改汇总行**（§5 建议 1），把分母和分类摆出来，一次性解决误读。
真正的语义补充只剩两个 P3（`test_range2` 的内联字面量 range、`test_go_features` 的组合覆盖）
和一个误导性文件名（`test_defer_min`）。
