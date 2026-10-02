# B04 no_golden 用例盘点（42 个缺 `.expected` 的 `.eko`）

> **性质:纯调查,一条代码都没改。** 未新建/修改任何 `.expected`、未改任何 `.eko`、
> 未改 `ci_check.py` / `run_all_expected.py` / 任何 `interpreter/**` 文件。
> 未执行任何 git 写操作(`git status` / `git diff` 只读用过)。
> 测量脚本在 `%TEMP%\opencode\probe_nogolden.py`,不在仓库内。
>
> 基线 exe:`build\baseline\ekoc.exe`
> sha256 = `1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79`
> 跑前跑后各校验一次,一致(命令见 §2)。
>
> **测量时刻:2026-10-01 14:09:59**(下面凡写"42"都是这个时刻的数字,见 §1.2 关于移动靶)。

---

## §0 结论摘要(先说结果)

**一句话:42 个里只有 12 个"能补且值得补",8 个"不能补",7 个"补了是删文件更划算",
剩下 15 个是基准/dumper/并发这类"框架不支持表达"的对象。**
门禁 `no_golden=42` 想变成 0,**靠补 `.expected` 做不到** —— 门禁的判据是
"有 `.eko` 就必须有 `.expected`",而负例、基准、dumper 冒烟天生不该有 golden。
**真正的问题是门禁判据错,不是用例欠账。**

| 分类 | 数量 | 能不能有 `.expected` |
|---|---|---|
| **A 能补(程序设计上应该成功、输出是设计者意图)** | **12** | 能,且**值得**补 |
| **B 能补但建议删文件**(与有 golden 的用例字节级重复) | **7** | 能,但补了是纯冗余 |
| **C 能补但无价值**(已被别处 golden 覆盖 / 一行式残留) | **12** | 能,但补了不增安全 |
| **D 不能补**(故意失败 / 输出即错误消息) | **4** | **不能,补了=把报错固化成基线** |
| **E 不能补(输出不是程序语义,是工具产物)** | **7** | **不能,golden 表达不了** |
| **F 反面教材,单独列节**(4 个 `nogc_lifetime_*`) | 4(见 §3) | 分两种,见 §3 |

12 + 7 + 12 + 4 + 7 = **42** ✅

### §0.1 最需要决策的一条

`nogc_lifetime_escape.eko` 是**唯一一个"注释承诺的行为与实测行为不一致"**的用例:
它的注释写「**正例**:应当被拦下」,实测在**默认路径下 rc=0 照常打印**,
只有加 `--gc=none` 才 rc=1。**给它补 golden 有两种截然相反的后果:**

- 补 `{k: [1, 2, 3]}` ⇒ **把"逃逸检查漏报"固化成规范**。这正是任务里
  反复强调的"不要给已知错误行为写 `.expected`"。
- 补编译错误 ⇒ 默认路径下立刻每天假失败。

**结论:它不能有 golden,除非门禁能表达"这一格必须报错"。**
处置见 §3.1。

### §0.2 与 2026-09-30 那份审计的差异(必须说明)

`doc/audit-skipped-cases.md` 当时盘的是 **38 个**,结论是「P0 数量 = 0,
没有一个是本该有 golden 却漏了」。本次是 **42 个**,两处实质差异:

| 项 | 09-30 审计 | 本次实测 | 差异原因 |
|---|---|---|---|
| 总数 | 38 | **42** | 中间新增了 4 个 `nogc_lifetime_*`(09-30 23:55) |
| `nogc_lifetime_escape` | 未收录 | **默认 rc=0,注释与实测不符** | 那 4 个是审计之后才加的 |
| `test_net_concurrent` | rc=0 / 8 行 | **观察到一次 `0xC0000005` 访问违例** | 并发偶发,见 §5.2 |

**那份审计的结论我没有推翻,但它的适用范围是当时的 38 个,不含新的 4 个 lifetime 用例。**

---

## §1 数字从目录扫描得出(不写死)

### §1.1 门禁口径

`tools/ci_check.py:148-162` 的 `discover()`,逐字:

```python
148: def discover():
155:     all_eko = sorted(f for f in os.listdir(TESTDIR) if f.endswith(".eko"))
156:     exp_names = set(f for f in os.listdir(TESTDIR) if f.endswith(".expected"))
157:     gated, no_golden = [], []
158:     for f in all_eko:
159:         (gated if f[:-4] + ".expected" in exp_names else no_golden).append(f)
```

`857: if hard or no_golden:` ⇒ 只要 `no_golden` 非空就 `exit 2`。

### §1.2 三次扫描,数字是移动靶但结论稳定

```
扫描时刻                .eko  .expected  no_golden
2026-10-01 14:02:16      118      76        42      <- 开工时
2026-10-01 14:07:42      120      78        42
2026-10-01 14:09:59      123      81        42      <- 定稿
2026-10-01 14:15:29      129      87        42      <- 收尾复核
```

**`.eko` 从 118 涨到 129,`no_golden` 四次扫描始终是 42。**
并行线在这 13 分钟里加了 11 个新用例(`nogc_escape_return_array`、
`nogc_mode_oracle`、`nogc_alias_*` ×4、`nogc_root_*` ×5 等),
**全部自带 `.expected`** —— 方案 §0.2 的纪律正在被执行。

`git status --porcelain` 实测这 11 个新文件都是成对的 `?? x.eko` + `?? x.expected`,
**没有一个落进 `no_golden`**。这是方案 §0.2 那条硬约束正在生效的直接证据。

> 这说明 **42 是一个"稳态历史欠账",不是"正在增长的欠账"**。
> 报告里读到这个数字时,应当理解为"42 个历史遗留 + 当前零新增"。

### §1.3 42 个文件名的定稿清单

```
 1. cmp.eko                      22. simple.eko
 2. debug.eko                    23. test_ast.eko
 3. func_demo.eko                24. test_ast2.eko
 4. func_full.eko                25. test_bad.eko
 5. g.eko                        26. test_bad_bare.eko
 6. gc_churn.eko                 27. test_closure.eko
 7. gc_oom.eko                   28. test_colon_assign.eko
 8. ifx.eko                      29. test_defer_min.eko
 9. min2.eko                     30. test_go_features.eko
10. min3.eko                     31. test_int.eko
11. nogc_lifetime_escape.eko     32. test_int_str.eko
12. nogc_lifetime_nostore_ok.eko 33. test_int_val.eko
13. nogc_lifetime_param_ok.eko   34. test_int2.eko
14. nogc_lifetime_scalar_ok.eko  35. test_ir_basic.eko
15. probe_map_member.eko         36. test_ir_func.eko
16. probe_speed_arith.eko        37. test_net_concurrent.eko
17. probe_speed_call.eko         38. test_range_simple.eko
18. probe_speed_loop.eko         39. test_range2.eko
19. probe_speed_str.eko          40. test_short_decl.eko
20. probe_speed_str12.eko        41. test_simple_add.eko
21. rec.eko                      42. test_var.eko
```

---

## §2 测量方法与有效性保证

### §2.1 固定 exe(硬隔离规则 2)

```
跑前 Get-FileHash build\baseline\ekoc.exe -Algorithm SHA256
  = 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79
跑后 = 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79
一致性: OK 期间未被替换,结果有效
```

**没有跑 `build.bat`,没有碰 `interpreter/ekoc.exe`。**

### §2.2 三个硬约束都遵守了(方案 §3.3)

| 约束 | 本次怎么做的 |
|---|---|
| 固定 exe 副本 | `EKO_BIN` 指向 `build\baseline\ekoc.exe`,跑前跑后比 sha256 |
| cwd 必须是 ekolang | 脚本里 `subprocess.run(..., cwd=ROOT)`,不依赖调用者 |
| 临时工作区要 `lib/` 邻居 | 每个用例复制到 `TemporaryDirectory` + `shutil.copytree(test/lib)` |

调用形态与 `run_all_expected.py:99` 对齐:`ekoc --no-cache <file>`,
只把超时从 8s 放宽到 60s(`probe_speed_*` 要 4~5s,8s 边缘不适合二次验证)。

### §2.3 一处需要记的环境事实:ekoc.exe 是动态链接的

第一次跑 42 个用例**全部返回 `rc=3221225781`(0xC0000135 = STATUS_DLL_NOT_FOUND)**,
stdout/stderr 全 0 字节。若不复查,会得出"42 个用例全是空输出"的荒谬结论。

根因:`ekoc.exe` import 了 `libgcc_s_seh-1.dll` / `libstdc++-6.dll` / `libwinpthread-1.dll`,
而 opencode 服务进程的 PATH 冻结在 13:40 那次 PATH 修改之前,不含 MinGW 目录。

**补正一条管理者插播里的说法**:插播说「跑 ekoc.exe 只需要 EKO_BIN,不需要改 PATH」——
**这是错的**,ekoc.exe 同样需要那三个 DLL。
后续处置已把这三个 DLL 复制到 `build\baseline\` exe 旁边,现在确实零 PATH 依赖。
本次已用清空 PATH(`C:\Windows\system32;C:\Windows`)复跑一遍确认:

```
PATH = C:\Windows\system32;C:\Windows
ekoc --version -> ekoc 0.1.0, rc=0
两次独立全量跑（run1 带 MinGW PATH / run2 完全不带）差异 = 2/43
```

差异的 2 条都不是 PATH 引起的:`nogc_escape_return_array.eko` 是并行线在两次跑之间
新建的文件,`test_net_concurrent.eko` 是并发偶发(见 §5.2)。

---

## §3 反面教材:4 个 `nogc_lifetime_*`(单独一节)

### §3.1 实测结果 —— 注释与实测**不一致**

这 4 个文件 mtime 全是 `09-30 23:55`,都在 `test/` 里、有源码、有注释、
**注释里连"预期"都写清楚了**,但**没有 `.expected`,所以从不被任何 runner 跑到。**

实测(`ekoc --no-cache`,cwd=`test/`):

| 文件 | 注释声明的预期 | **默认路径实测** | **`--gc=none` 实测** | 一致? |
|---|---|---|---|---|
| `nogc_lifetime_escape` | 「**正例**:应当被拦下」 | **rc=0** 打印 `{k: [1, 2, 3]}` | **rc=1** 长错误消息 | ❌ **不一致** |
| `nogc_lifetime_nostore_ok` | 反例2:无论 GC 开关都必须通过 | rc=0 打印 `3` | rc=0 打印 `3` | ✅ |
| `nogc_lifetime_param_ok` | 反例3:必须放行 | rc=0 打印 `7` | rc=0 打印 `7` | ✅ |
| `nogc_lifetime_scalar_ok` | 反例1:必须放行 | rc=0 打印 `42` | rc=0 打印 `42` | ✅ |

`--gc=none` 下 escape 用例的真实输出:

```
错误 [13:11]: 不能把局部对象 "x"（数组）存进要返回的 map "m":当前程序没有 import "gc",
局部对象活不过它的作用域,函数返回后 "m"["..."] 里是一个已释放的指针,读取它不会报错而是
静默返回错数据。
    两种改法:(1) 顶部加 import "gc" 切回 GC;
              (2) 不把局部对象存进返回的 map(例如在外层构造、或只存标量)。
rc=1
```

### §3.2 为什么 `escape` 那条注释不算错

注释写的是三行真值表,只写了 `--gc=none` / 默认 / `--gc=none + import "gc"`,
**但没说"哪个是默认路径"**。实测:检查器只在 `--gc=none`(即无 GC 的 arena 路径)下启用,
默认 mark-sweep 路径不检查。**注释本身没写错,是它没标注"需要显式加 `--gc=none` 才触发"。**

### §3.3 处置建议(交给下一轮,本轮未做)

| 文件 | 建议 | 理由 |
|---|---|---|
| `nogc_lifetime_scalar_ok` | **补 golden,内容 `42`,风险最低** | 三种模式输出都是 `42`,语义可从语言语义推导,不存在"错误行为"的可能 |
| `nogc_lifetime_param_ok` | **补 golden,内容 `7`** | 同上 |
| `nogc_lifetime_nostore_ok` | **补 golden,内容 `3`,但先补注释** | 输出 `3` 正确;但注释要写明"三种模式都输出 3" |
| `nogc_lifetime_escape` | **不能补 golden**,要在文件头加 `// 需 --gc=none 才触发检查` 标注 | 见下 |

**`nogc_lifetime_escape` 为什么不能补:**

补 `{k: [1, 2, 3]}` = **把逃逸检查的漏报固化成黄金基线**。
将来 B2 逃逸分析落地、或检查器改成默认路径也检查,这个用例会**变成假失败**——
但那时的失败是**正确的失败**,而 golden 会说它是错的。

补编译错误 = 默认路径下**每天假失败**。

**正解是让框架能表达"这一格必须报错"**,即方案 §0.2 建议 2 的 `.xfail` 机制。
在 `.xfail` 落地前,这个用例的正确处置是**保持无 golden + 文件头加标注**。

---

## §4 主表:42 个逐个判定

列含义:
- **形态** = 实测的输出形态(`stdout` / `stderr` / `非零 rc` / `无输出` / `并发不确定`)
- **能补?** = 按任务判据的三分类:**能补 / 不能补 / 人工判断**
- **风险** = 补错会不会把错误行为固化成基线:**低 / 中 / 高**
- 所有 rc/输出都是**实测**,不是推导。
- 确定性:输出敏感的 7 个用例各跑 5 次,stdout sha12 全部 5/5 相同(§5.3)。

### §4.1 A 类:能补,且值得补(12 个)

这 12 个满足全部三条:**rc=0**、输出是**设计者意图的一部分**、输出可从语言语义
**独立推导**(不需要跑一遍才知道对不对)。

| # | 文件 | 用途 | 形态 | 实测输出 | 能补? | 风险 | 备注 |
|---|---|---|---|---|---|---|---|
| 1 | `test_range2.eko` | range **内联数组字面量** `for v := range [10,20]` | stdout | `1/10/20/done` | **能** | 低 | 方案 §4 审计判 P3:这是**唯一实质覆盖缺口**(`test_range.eko` 只测具名变量) |
| 2 | `test_go_features.eko` | 8 组 Go 风格特性**跑在一起** | stdout | 13 行,末尾 `Go style features test passed!` | **能** | 低 | 逐项已被别处覆盖,缺的只是**这个组合**(P3) |
| 3 | `test_int.eko` | `int("123")` 字面量式转换 | stdout | `123` | **能** | 低 | 被 `test_type_conv` 覆盖,但补上零成本 |
| 4 | `test_int_str.eko` | `int("123")` 短声明式 | stdout | `123` | **能** | 低 | 同 #3,仅差 `var`/`:=` |
| 5 | `test_int_val.eko` | 整数字面量声明打印 | stdout | `123` | **能** | 低 | |
| 6 | `test_int2.eko` | 字符串变量 + `int()` 转换两步 | stdout | `123` / `123` | **能** | 低 | |
| 7 | `test_var.eko` | `var x = 10` | stdout | `10` | **能** | 低 | |
| 8 | `test_simple_add.eko` | `print(1 + 2)` | stdout | `3` | **能** | 低 | |
| 9 | `min2.eko` | 两个平凡函数 | stdout | `42` / `7` | **能** | 低 | |
| 10 | `min3.eko` | 平凡计数函数 + while | stdout | `3` / `9` | **能** | 低 | |
| 11 | `func_full.eko` | fib / fact / greet 三函数演示 | stdout | `55` / `120` / `42` | **能** | 低 | `fact(5)=120`、`fib(10)=55` 可手算 |
| 12 | `test_ir_basic.eko` | 「T5 验收:IR dump 基础」 | stdout | `3` | **能** | 低 | 见 §5.1 的保留意见 |

### §4.2 B 类:能补,但建议删文件而不是补(7 个)

**这 7 个是字节级孪生**:与 `test_` 开头的版本 **SHA256 完全相同**,而孪生**已有 golden**。
实测本次输出与孪生 golden **换行归一化后逐字节相同**。

```
cmp.eko        vs test_cmp.eko        identical=True   (孪生 有.expected)
debug.eko      vs test_debug.eko      identical=True   (孪生 有.expected)
func_demo.eko  vs test_func_demo.eko  identical=True   (孪生 有.expected)
g.eko          vs test_g.eko          identical=True   (孪生 有.expected)
ifx.eko        vs test_ifx.eko        identical=True   (孪生 有.expected)
rec.eko        vs test_rec.eko        identical=True   (孪生 有.expected)
simple.eko     vs test_simple.eko     identical=True   (孪生 有.expected)
```

| # | 文件 | 用途 | 形态 | 实测输出 | 能补? | 风险 | 建议 |
|---|---|---|---|---|---|---|---|
| 13 | `cmp.eko` | `<` `<=` 比较 | stdout | `false`/`true`/`true` | 能 | 低 | **删文件**(改名时残留) |
| 14 | `debug.eko` | 算术 + 单参函数 + fib | stdout | 8 行 `55/9/5/5/1/1/5/55` | 能 | 低 | 删 |
| 15 | `func_demo.eko` | 两参加法 | stdout | `3`/`30` | 能 | 低 | 删 |
| 16 | `g.eko` | 平凡函数 | stdout | `7`/`3` | 能 | 低 | 删 |
| 17 | `ifx.eko` | `if` 提前 return | stdout | `1`/`99` | 能 | 低 | 删 |
| 18 | `rec.eko` | 递归 fib | stdout | `55` | 能 | 低 | 删 |
| 19 | `simple.eko` | `print(1+2)` | stdout | `3` | 能 | 低 | 删 |

> 删文件的**前置条件**:`python test/native_diff.py --list` 确认无引用。
> 实测 42 个**全部在 native_diff 覆盖内**(§4.5),删掉会让该数字掉到 35,
> 但 `no_golden` 也同时掉 7 个 —— 这是净收益。
> **本轮未删任何一个**(只读任务)。

### §4.3 C 类:能补,但补了不增安全(6 个)

内容已被别处有 golden 的用例**实质覆盖**。补 golden 是"零风险的冗余",
但**不是净收益** —— 它把门禁数字改小,却没多抓一个 bug。

| # | 文件 | 用途 | 形态 | 实测输出 | 能补? | 风险 | 已被谁覆盖 |
|---|---|---|---|---|---|---|---|
| 20 | `test_closure.eko` | 闭包读捕获变量 | stdout | `10` | 能 | 低 | `test_native_gaps.eko` §2/§3 覆盖更全 |
| 21 | `probe_map_member.eko` | map 成员 `.x` 与 `+=` | stdout | `1`/`11` | 能 | 低 | `test_class_map.eko` |
| 22 | `test_range_simple.eko` | `range` 具名数组 | stdout | `10`/`20`/`30` | 能 | 低 | `test_range.eko` 首个 case |
| 23 | `test_colon_assign.eko` | `:=` 短声明 | stdout | `10` | 能 | 低 | 与 `test_short_decl.eko` **SHA256 完全相同**(两个都没 golden) |
| 24 | `test_short_decl.eko` | `:=` 短声明 | stdout | `10` | 能 | 低 | 同上,**二者互为副本,建议留一个** |
| 25 | `test_defer_min.eko` | 名字说测 defer | stdout | `before`/`hello`/`after` | 能 | **中** | ⚠ **文件里根本没有 `defer` 关键字**,是空跑。`test_defer` / `test_defer_args` 已彻底覆盖 |

> `test_defer_min` 风险标 **中** 而非低:补 golden 会让一个**误导性文件名**
> 变成"看起来有覆盖的误导性文件名" —— 以后有人看名字以为 defer 被钉住了,
> 而 golden 只是把 `before/hello/after` 三行钉住,不证明任何 defer 行为。
> **建议改名或删除,而不是补 golden。**

### §4.4 D 类:不能补 —— 程序本来就该失败(4 个)

**判据命中:rc≠0 是正确行为,输出是错误消息。补 golden 等于把"报错"钉成基线,
一旦将来错误消息改进就假失败。**

| # | 文件 | 用途 | 形态 | 实测 rc + stderr 原文 | 能补? | 风险 |
|---|---|---|---|---|---|---|
| 31 | `test_bad.eko` | 故意坏语法 `var x = ;` | **非零 rc + stderr** | rc=1,`错误 [2:13]: 期望表达式(遇到 ';')` | **不能** | **高** |
| 32 | `test_bad_bare.eko` | 裸标识符当语句(Go 式 "evaluated but not used") | **非零 rc + stderr** | rc=1,`错误 [10:1]: 'noop' 只能作为赋值或调用的左值,不能单独作为语句` | **不能** | **高** |
| 33 | `test_ast.eko` | AST dumper 冒烟,**含循环外 break** | **非零 rc + stderr** | rc=1,`错误 [34:5]: 'break' / 'continue' 只能出现在循环里` | **不能** | **高** |
| 34 | `test_ast2.eko` | AST dumper 冒烟,**`arr` 未声明** | **非零 rc + stderr** | rc=1,`错误 [7:5]: 变量 'arr' 未声明` | **不能** | **高** |

> **注意 #33/#34 的性质**:它们**本来是想成功**的 dumper 冒烟用例
> (注释写「T5 验收」「AST dumper 冒烟」),但**语义收紧后已经失效了**。
> 这是「冒烟用例过期」,**不是**故意负例。
> - 补 golden 记下报错 = 把"用例会挂"固化成规范 ❌
> - 修好用例(去掉循环外 break、给 `arr` 声明)才能变成 A 类 ✅
>
> **推荐处置:修,而不是补。** 修好后它们的输出是可推导的
> (`test_ast` 去掉 break/continue 后应输出 `0/1/2` + `forty-five`;
> `test_ast2` 里 `arr`/`obj` 都未声明,修起来要先造对象,见 §5.1)。

### §4.5 E 类:不能补 —— 输出不是程序语义(9 个)

**判据命中:stdout 里的东西不是"程序的正确输出",而是基准数字、
dumper 产物、或并发的不确定序列。golden 这个格式表达不了它们。**

| # | 文件 | 用途 | 形态 | 实测 | 能补? | 风险 | 为什么不能补 |
|---|---|---|---|---|---|---|---|
| 35 | `probe_speed_arith.eko` | 算术累加基准 | stdout + **4s 耗时** | `449999985000000`,**3.9~4.9s** | **不能** | **高** | ① 输出可推导(Σ0..29999999)但 ② **实测 3.9s,`run_all_expected.py:42` 的 `TIMEOUT_VM=8`,并发下会随机超时** |
| 36 | `probe_speed_loop.eko` | 纯整数空循环 | stdout + **4~5s 耗时** | `50000000`,**4.2~4.7s** | **不能** | **高** | 同上,余量仅 ~3.8s |
| 37 | `probe_speed_str.eko` | 字符串密集基准 | stdout + 1.3s | `4` | **不能** | 中 | 它是 **`bench_ekovalue.py` / `bench.ps1` 的输入**,计时才是被测对象 |
| 38 | `probe_speed_str12.eko` | 16 字节字符串基准 | stdout + 0.6s | `16` | **不能** | 中 | 同上;文件注释自述 native 侧要跑、内存要节制 |
| 39 | `probe_speed_call.eko` | 递归调用基准 | stdout + 0.45s | `832040`(fib(30)) | **不能** | 中 | 同 #37,`bench.ps1` 引用它 |
| 40 | `test_ir_func.eko` | IR dumper 冒烟,**零断言** | **无输出** | rc=0,**stdout 0 字节**;`--dump-ir` 才出 **161 行** | **不能** | 中 | 空 golden 是"断言程序没说话",不是"断言它算对了"。`--dump-ir` 产物**每行都含寄存器名/地址,不适合当 golden** |
| 41 | `gc_churn.eko` | GC 压力,验证小堆下能回收 | stdout **4042 字节** | rc=0,`[1..10]` + **4000 个 `x`** + `CHURN_OK` | **不能** | 中 | 输出主体是 4KB 垃圾串,**golden 无意义**;设计用途是配 `--max-heap`(实测 1M/4M/16M 都能 rc=0 跑完) |
| 42 | `gc_oom.eko` | 受控 OOM 验证 | **stdout 含哨兵** | **rc=0,打印 `SHOULD_NOT_REACH`** | **不能** | **高** | ⚠ **裸跑会"假通过"并打出哨兵**。实测加 `--max-heap 1048576` 才 rc=1 `OutOfMemory: requested 408 bytes but heap limit reached after GC`。**给它配含 `SHOULD_NOT_REACH` 的 golden = 把 bug 钉成规范** |

> **#42 `gc_oom` 是整个 42 个里最危险的一个。** 名字叫 oom,裸跑却 rc=0 成功。
> 谁要是"顺手跑一下 gen_expected",就得到一个 `SHOULD_NOT_REACH` 的黄金基线,
> 把"该 OOM 却不 OOM"永久固化。

### §4.6 并发用例:单独说明(`test_net_concurrent`,已计入 E 类的 9 个)

| 文件 | 形态 | 实测 | 能补? | 风险 |
|---|---|---|---|---|
| `test_net_concurrent.eko` | **并发,顺序不确定** | 5 次重复:全 rc=0 / 8 行 `9` / stdout sha 恒为 `5EE92E4223AA`;但**全量探针那一轮观察到一次 rc=`3221225477`(0xC0000005 访问违例),stdout 只有 `0`** | **不能** | **高** |

文件头注释**自己就说明了为什么不该有 golden**:

> 输出是 8 行 "9",但**顺序不确定**(协程并发写 stdout),所以本文件
> 刻意不配 .expected,不进精确比对的回归套件;由 `run_net_concurrent.ps1`
> 单独校验「退出码 0 + 恰好 8 行」。

**这是唯一一个"作者主动、明确、有理由地不配 golden"的用例**,理由已写进文件头。
即便框架支持 `// diff: unordered`(`run_all_expected.py:61`),
它也不该进 golden 集 —— 因为它**偶发访问违例**(§5.2)。
(注:§5.3 实测显示它 8 行输出全是 `9`,顺序其实无所谓;
文件头"顺序不确定"这个理由不够准确,真正的原因是偶发崩溃。)

### §4.7 native_diff 覆盖:42 个**全部**在跑

```
$ python test\native_diff.py --list    -> 123 个
no_golden 数                          -> 42
no_golden 中未被 native_diff 覆盖      -> 0
```

`native_diff.py:357-358` 只排除 `_` 前缀,**没有 `.expected` 条件**。
所以这 42 个**全都在双后端差分里跑着**,只是判据是"两端一致"而非"绝对值正确"。

> 这**不代表它们安全**。`run_all_expected.py` 头部注释(第 8-16 行)论证过:
> 两端**错得一样**时 `native_diff` 放行,而那正是最危险的一类。
> **golden 轴在这 42 个上是空的。**

---

## §5 需要人工判断的 5 个(单独点出来)

任务判据里「需要人工判断」= 跑得通但输出看不出对错。这 5 个就是。

| 文件 | 为什么需要人工判断 | 我的判断 | 建议 |
|---|---|---|---|
| `gc_oom.eko` | 裸跑 rc=0 且打出 `SHOULD_NOT_REACH`,**"成功"本身可疑** | 这是**真 bug**(该 OOM 未 OOM),不是设计意图。方案 §2 维度 5 已把它列为"现状不满足,正是要修的" | **不补 golden**,走 `--max-heap` 专用套件 |
| `test_ast.eko` | 注释说"AST dumper 冒烟",但它 rc=1。**不知道该以谁为准** | 用例**过期**了(循环外 `break` 现在被正确拒绝) | **修用例**,不要补 golden |
| `test_ast2.eko` | 同上,`arr` 未声明 | 同上 | **修用例**(需先造 `arr`/`obj`) |
| `test_ir_func.eko` | rc=0 但 **stdout 0 字节**。"没有输出"是正确还是哑火? | 哑火但无害 —— 它**只**为 `--dump-ir` 而生,裸跑零断言是设计如此 | **不补 golden**(空 golden 无意义),改由 IR 层测试覆盖 |
| `probe_speed_*` ×5 | 输出是数字,但**被测的是耗时不是数字** | 数字可推导,基准意义在时间 | **不补 golden**,走 `bench.ps1` |

### §5.1 保留意见:`--dump-ir` 产物不适合当 golden

我实测了 dumper 路径(**只读,没建任何 `.expected`**):

```
test_ir_func.eko  裸跑    rc=0  stdout 0 字节
test_ir_func.eko  --dump-ir rc=0  161 行
test_ir_basic.eko --dump-ir rc=0  160 行
test_ast.eko      --dump-ast rc=0
test_ast2.eko     --dump-ast rc=0
```

`--dump-ir` 确实能出内容,但 **dumper 每次重构都会全变**,
把它钉成 golden 会让**重构本身变成门禁红灯**。方案 §4.3 说的"改 golden 让测试变绿"
在这里会反向变成"重构 dumper 就要改 161 行 golden"。**不建议。**

### §5.2 唯一的稳定性风险:`test_net_concurrent`

- 在 `test/` 目录连跑 5 次:全 rc=0 / 8 行 / stdout sha 恒定
- 在临时工作区(探针条件,cwd=ekolang)连跑 **20 次:0 异常**
- **但全量探针那一轮出现过一次 `rc=3221225477`(0xC0000005 访问违例),stdout 只有 `0`**

`0xC0000005` 是真崩溃,不是语义失败。**它偶发**。
这构成"不能给它配 golden"的**独立理由**(文件头给的理由是顺序不确定,
但 §5.3 实测表明顺序其实无关 —— 真正站得住的理由是这个偶发崩溃)。

> `run_all_expected.py:49` 有 `LAUNCH_FAILED = 4294967295` 的重试机制,
> **但没有覆盖 `0xC0000005`**。若将来把它纳入套件,需要先加这一类崩溃的处理。

### §5.3 确定性实测(5 次重复,stdout sha12)

输出敏感的用例各跑 5 次,判断"补 golden 会不会引入不确定性":

```
test_go_features.eko       rc=0/A82BB6657091/13行 ×5   5/5 相同
gc_churn.eko               rc=0/9000CE420F8E/3行   ×5   5/5 相同
test_net_concurrent.eko    rc=0/5EE92E4223AA/8行   ×5   5/5 相同
nogc_lifetime_escape.eko   rc=0/DECCF2C48DD2/1行   ×5   5/5 相同
probe_map_member.eko       rc=0/B6E85E6A3BDD/2行   ×5   5/5 相同
test_range2.eko            rc=0/AEB6E15F9E52/4行   ×5   5/5 相同
test_defer_min.eko         rc=0/668D10C9D4FB/3行   ×5   5/5 相同
```

**注意 `test_net_concurrent` 在这 5 次里 sha 恒定** —— 因为它 8 行输出**全是 `9`**,
排序无关。文件头担心的"顺序不确定"对**全同值**输出不构成威胁。
但 §5.2 的 `0xC0000005` 是另一回事,那个是偶发崩溃,与顺序无关。

> **这修正了文件头注释的一处隐患**:它按"顺序不确定"拒绝配 golden,
> 而实测输出全是相同的 `9`,顺序其实无所谓。真正的拒绝理由应该是
> **偶发访问违例**,而不是顺序。建议把这个理由写进文件头注释。

---

## §6 口径说明:分类计数怎么凑到 42

任务给的模板有 6 列,但「能补」这一列实际是三分类(能补 / 不能补 / 人工判断)。
我把「不能补」拆成 D(该失败)和 E(非语义输出)两类,因为**这两类的处置完全不同**:

| 类别 | 数量 | 文件 |
|---|---|---|
| A 能补且值得补 | **12** | `test_range2`, `test_go_features`, `test_int`, `test_int_str`, `test_int_val`, `test_int2`, `test_var`, `test_simple_add`, `min2`, `min3`, `func_full`, `test_ir_basic` |
| B 能补但建议删(字节级孪生) | **7** | `cmp`, `debug`, `func_demo`, `g`, `ifx`, `rec`, `simple` |
| C 能补但无价值(已被覆盖) | **6** | `test_closure`, `probe_map_member`, `test_range_simple`, `test_colon_assign`, `test_short_decl`, `test_defer_min` |
| D 不能补(该失败) | **4** | `test_bad`, `test_bad_bare`, `test_ast`, `test_ast2` |
| E 不能补(非语义输出) | **9** | `probe_speed_arith`, `probe_speed_loop`, `probe_speed_str`, `probe_speed_str12`, `probe_speed_call`, `test_ir_func`, `gc_churn`, `gc_oom`, `test_net_concurrent` |
| F `nogc_lifetime_*`(单独列节 §3) | **4** | `nogc_lifetime_escape`(**不能补**), `scalar_ok`/`param_ok`/`nostore_ok`(能补,低风险) |
| **合计** | **42** | ✅ |

**§3 的 4 个**在本表里单列一行(F),避免与 A/B/C/D/E 重复计数:
`nogc_lifetime_escape` 归 F(不能补),
另 3 个若按"能补"处置则与 A 类同性质(低风险、可从语义推导)。

---

## §7 门禁现状与"怎么才能变绿"

### §7.1 现状

```
no_golden = 42   (测量时刻 2026-10-01 14:09:59)
=> ci_check.py:857  if hard or no_golden:  ->  exit 2
```

**门禁永久红灯。** 数字稳定(§1.2),不是正在增长。

### §7.2 光靠补 `.expected` 补不完 —— 这是判据问题

按 §6 的分类:

| 动作 | `no_golden` 变化 | 副作用 |
|---|---|---|
| 补 A 类 12 个 | 42 → 30 | 真收益:+12 条 golden 轴 |
| 删 B 类 7 个 | 30 → 23 | 需先确认 `native_diff --list` 无引用 |
| 补 F 类 3 个(能补的) | 23 → 20 | 真收益 |
| **D 类 4 个** | **卡住** | 负例 / 过期冒烟,golden 表达不了 |
| **E 类 9 个** | **卡住** | 基准 / dumper / 并发,golden 表达不了 |

**即:最好情况也只能把 42 降到 20,剩下 20 个是框架性的。**
再往下走必须**改门禁判据本身**,而不是补文件。

### §7.3 三条建议(交给下一轮决策,本轮未实施)

**建议 A(最小改动、收益最大):让 `no_golden` 分级,只对"该有却没有"的硬失败。**

现状把四类完全不同的东西算成同一个数:

```
该有 golden 却没有   (A 类 12 个)  <- 真问题
故意失败             (D 类 4 个)   <- 不是问题
基准 / dumper / 并发 (E 类 9 个)   <- 不是问题
```

建议在 `.eko` 首行注释引入标记(`doc/audit-skipped-cases.md` §5 建议 3 已提过,
本文实测支持它),门禁只对**既无 golden 又无标记**的报 P0。
判据:「无 golden 且能跑通且无标记」⇒ 可疑 ⇒ 报警。

**建议 B:给 `test_bad` / `test_bad_bare` / `gc_oom` 引入 `.xfail` 机制。**
方案 §0.2 建议 2、§4.2 已论证。实测这 3 个的 stderr 是稳定的
(5 次重复 sha 恒定),`.xfail` 可以写"stderr 关键片段"而不是全文,
这样错误消息改进不会假失败。

**建议 C:`nogc_lifetime_escape` 必须标出触发条件。**
它是唯一"注释承诺 ≠ 实测行为"的用例。补一行
`// 仅在 --gc=none 下触发检查;默认 mark-sweep 路径下 rc=0 是已知的漏报`
就能消除误读,比补 golden 安全得多。

### §7.4 已完成的地基(不在本轮范围,但影响判断)

`test/gen_expected.py` 与 `test/mkexpected.py` **已被并行线加上 `--force` 防护**
(方案 §4.3 防线 1)。实测确认:

```
gen_expected.py:35:  if os.path.exists(dst) and not args.force:
gen_expected.py:10:  默认**只允许新建** .expected;已存在时必须显式 `--force` 才覆盖。
mkexpected.py:47:    if os.path.exists(out) and not force:
```

**这意味着 §4.3 的"手滑跑一下 gen_expected"威胁已被堵死。**
本文里"补错了会固化错误行为"的风险评级,**在有 `--force` 的前提下全部成立且可控**。

---

## §8 本轮改动清单

**代码改动:0 个文件。**
**`.expected` 改动:0 个文件**(未新建、未修改)。
**`.eko` 改动:0 个文件。**
**新建:1 个文件** —— `doc/b04-no-golden-inventory.md`(本文)。

- 测量脚本:`%TEMP%\opencode\probe_nogolden.py` + `nogolden_probe.json`,**不在仓库内**
- 临时工作区:每次 `TemporaryDirectory`,`with` 退出即清理;`lib/` 只读复制
- **未跑 `build.bat`,未碰 `interpreter/ekoc.exe`**
  (`git status --porcelain interpreter` 输出为空,实测确认)
- **未执行任何 git 写操作**(`git status --porcelain` / `git diff --stat` 只读)

收尾复核(14:15:29):基线 exe sha256 仍为
`1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79`;
`no_golden` = 42;本文 §1.3 的 42 个文件名与目录扫描**逐条一致**(自动比对,差异 0)。

---

## §9 待验清单(本轮没做,不下结论)

| 编号 | 待验项 | 为什么本轮没验 |
|---|---|---|
| V1 | 补 A 类 12 个 golden 后 `run_all_expected.py` 是否仍全绿 | 本轮只读,禁止建 `.expected` |
| V2 | 删 B 类 7 个后 `native_diff --list` 从 123 掉到 116 是否可接受 | 需确认无外部脚本依赖 |
| V3 | `test_net_concurrent` 的 `0xC0000005` 复现率与根因 | 20 次重跑 0 复现,样本不足 |
| V4 | `--gc=none` 下 A 类 12 个输出是否与默认路径逐字节相同 | 本轮只跑默认路径;A 类补 golden 前应先跑双模式 |
| V5 | `test_ast` / `test_ast2` 修好后的正确输出是什么 | 需要改 `.eko`,本轮禁止 |
