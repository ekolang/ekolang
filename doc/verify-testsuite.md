# 测试套件独立核查：71/72 这个数字到底证明了什么

> 日期：2026-09-30
> 核查者：**未参与过测试框架建设**，也未参与过大部分 golden 的编写。
> 目的：回答「这 71 个通过是否真的有效」。
> 全程只读。未修改 `test/` 下任何文件，未 `git add/commit/reset/stash`。

---

## 0. 结论先行

**「71/72 通过」证明的是：输出与 golden 冻结那一刻一致。**
**它不证明输出正确 —— 除非能证明那个 golden 是人写出来并审过的。**

而 golden 的来源是**混合的**，且**大部分无法证明**：

| golden 来源 | 数量 | 能否证明 |
|---|---|---|
| Python 独立算出（`gen_unit_tests.py`） | **10** | ✅ 能。断言的是「Python 算的 == eko 算的」，不是同义反复 |
| 人写且**已被证明正确**（与实现相抵触而失败） | **1** | ✅ 能。`test_struct_decl` 正在抓一个真 bug |
| **来源不明** | **61** | ❌ **不能**。且仓库里存在一条命令就能把任意 golden 覆盖成当前输出 |

**这 61 个不是「已被证明是生成的」，而是「无论手写还是生成，通过与否都不携带任何信息」。**
理由：一条通过的手写断言和一条通过抓取的断言，产出的观察结果**完全一样**。
这是逻辑上的不可区分，不是证据不足。

**另外两条背景假设已被实测推翻**（详见 §1.3、§2.1）：
- 「VM/native 一致性零验证」→ **不成立**，实测 **69 例两端都对同一份 golden 通过**。
- 「71 通过」→ 当前实测是 **69 both-ok / 2 vm-only / 1 both-bad**，`--target both` 口径。

---

## 1. golden 是手写的还是生成的？

### 1.1 判定结果

**混合，且主体（61/72）不可判定。** 下面每一条都有可复核的行号。

### 1.2 可证明为「非抓取」的 11 个

#### （A）10 个 `test_unit*.expected` —— Python 独立算出 ✅

`test/gen_unit_tests.py` 在 **Python 里算出期望值**，再让 eko 打印同样的表达式：

```python
# gen_unit_tests.py:25-27
a, b = random.randint(0, 999), random.randint(0, 999)
lines.append(f"print({a} + {b});")
exp.append(str(a + b))          # ← Python 算的，不是 eko 跑出来的
```

这一条**结构上不可能是同义反复** —— 断言式是「Python 的 `a+b` == eko 的 `a+b`」。

而且作者处理得很细，两处体现了对语义差异的清醒认识：

```python
# gen_unit_tests.py:46,51  —— 故意只造整除用例
# 「整数除法（整除校验，结果必为整数）」
a = b * q                        # q 随机 1..99，b 随机 1..12

# gen_unit_tests.py:101  —— 复合表达式里同样避开
d = e * m                        # 保证 d/e 为整数
```

**这是必须的**：Python 的 `/` 是真除法（`7/2 = 3.5`），eko 的 `int/int` 是向零截断（`7/2 = 3`）。
若不避开，这 200 条断言会**必然失败**。作者没踩这个坑，说明是理解语义差异后设计的。

另有 `random.seed(20260809)`（第 13 行）保证可复现。

> **这 10 个文件是全套件里质量最高的部分**：1000 条断言，独立算出来，
> 且能在 VM 算错时抓到。

#### （B）1 个 `test_struct_decl.expected` —— 人写、且已被证明正确 ✅

这是任务点名要看的那个，结论明确：**它是手写的正确期望值，而且它现在正在抓一个真 bug。**

golden 写的是：
```
s1-decl {x: nil, y: nil}          s1-len 2
s2-new  {x: nil, y: nil}          s2-fwd {k: nil}
s3-empty {name: nil, age: nil}    s3-len 2
s4-wide {a: nil, ... , h: nil}   s4-len 8
```

实现实际输出的是：
```
s1-decl {x: nil, y: nil, int: nil}    s1-len 3
s2-new  {}                             s2-fwd {}
s3-empty {name: nil, age: nil, int: nil, str: nil}   s3-len 4
s4-wide {a: nil, ..., int: nil, h: nil}              s4-len 9
```

差异是**系统性的**：实现给结构体注入了一个**名为 `int` 的伪字段**（类型标注被当成了字段名），
`str` 同理。**17 行不一致**，`--target both` 实测全部列出。

**这个 golden 不可能是从实现抓来的** —— 抓来的话它会写 `s1-len 3`，而且测试会一直绿。
它现在是**红的**，这正是人写 golden 的行为特征。

> 附带一处不一致值得注意：`s2-new {}` vs golden `{x: nil, y: nil}` ——
> **声明**会注入伪字段，**`new`** 却是空 map。两条路径行为不同，这本身可能是个独立缺陷。
> （题面说 struct 线正在改 golden 与 parser，所以当前红是进行态，不是「golden 错了」。）

### 1.3 那 61 个：为什么不可判定 + 抓取机制确实存在

#### 抓取脚本确实存在，且零复核步骤

`test/mkexpected.py`：
```python
# mkexpected.py:45-48
out = os.path.join(HERE, name + '.expected')
io.open(out, 'wb').write(v.stdout)      # ← 逐字节写入 VM stdout，无人工复核
```

`test/gen_expected.py`：
```python
# gen_expected.py:20-24
r = subprocess.run([EKO, "--no-cache", src], capture_output=True, timeout=30)
out = r.stdout.replace(b"\r\n", b"\n").replace(b"\r", b"\n")
with open(dst, "wb") as f:
    f.write(out)                        # ← 同上
```

即：**一条命令 `python test/gen_expected.py <name>` 就能把任意 golden 替换成当前输出，
没有任何 diff 复核、没有「你确定吗」提示、没有留下「这是抓来的」的标记。**

`mkexpected.py:67-70` 甚至设计了无参模式，专门批量给「没有 `.expected`」的文件补 golden。
不过该模式有路径 bug（`os.path.join(HERE, 'test', ...)` = `test/test/`，该目录不存在，
`os.listdir` 会抛 `FileNotFoundError`）—— **所以批量路径从来没跑通过**，
只能逐个传名。这是个 bug，但**不影响**上面的结论：显式传名时抓取完全可用。

#### 时间线相关性

| commit | 时间 | 事件 |
|---|---|---|
| `2f647bf` | 09-23 14:51 | init。已有 **28** 个 golden。**此时抓取脚本尚不存在** |
| `a303c65` | 09-30 10:34 | **同时引入 `mkexpected.py` + `gen_expected.py` + `run_all_expected.py`，以及 29 个新 golden** |
| `26a17c9` | 09-30 14:07 | WIP snapshot（提交信息自述 *unverified build*），14 个 golden |
| `8dd758b` | 09-30 14:42 | 1 个（`test_struct_decl`，已证明手写） |

**29 个 golden 与抓取脚本在同一个 commit 里出现。** 这是很强的相关性，
但仍**不是证明** —— 同一个 commit 里既写了测试又写了抓取工具，是完全正常的开发顺序。

#### git 历史为什么无法回答这个问题

全仓只有 **4 个 commit**，没有任何「加一个用例 + 它的 golden」的粒度。
`2f647bf` 是整体 init（28 个 golden 一次进来），`a303c65` / `26a17c9` 是批量 WIP 快照。

**因此「首次出现的 commit」不携带来源信息** —— 我只能证明「它什么时候进仓库」，
证明不了「它怎么来的」。这是我实测后的结论，不是推测。

#### 我试过的字节指纹法：无效，如实记录

`mkexpected.py` 写的是 `v.stdout` 原始字节，所以**永不以 BOM 开头**、
**永不在末尾多一个空行**。理论上这可以区分「抓取」与「编辑器手写」。实测：

| 指纹 | 抓取脚本可能的取值 | 实测 72 个文件 |
|---|---|---|
| UTF-8 BOM | 不可能 | **0 个有** |
| 不以 `\n` 结尾 | 不可能 | **0 个** |
| 以 `\n\n` 结尾 | 不可能 | **0 个** |
| 恰好一个 `\n` 结尾 | 是 | **72 个全部是** |

**72 个文件签名完全一致，与两种来源都相容。这条查不出任何东西。**

### 1.4 我做不到的事（诚实边界）

- 无法证明那 61 个**是**抓取的 —— 也无法证明**不是**。
- 无法为任何一个具体 golden 追溯作者意图。
- **无法在不修改 `test/` 的前提下做实验**（例如故意改坏实现看哪些 golden 会红），
  而那本来是最直接的判定手段。

---

## 2. 比对逻辑严不严？

### 2.1 判定：比对逻辑本身是干净的 ✅

逐条查过，**没有发现假通过通道**。

| 检查项 | 结论 | 证据 |
|---|---|---|
| 逐行精确比对？ | **是，完全相等** | `run_all_expected.py:175` `got_cmp == exp_cmp` |
| 有模糊匹配/正则/子串？ | **无** | 全文只有一处 `compare()`（L120-123），仅在 unordered 时排序 |
| 空白容错？ | **无** | 唯一的归一化是 L52-53：`\r\n`/`\r` → `\n`。不动空格、不动大小写 |
| 末尾换行容错？ | **无** | 与上面相反，`run_all_expected` 连 `rstrip` 都没有（比 `diff_backends.py:106` 更严） |
| 退出码非 0 能否通过？ | **不能** | L175 要求 `rc == 0` |
| 行数不等怎么处理？ | **必然失败** | 字符串不等即失败；`show_diff`（L126-132）用 `<missing>` 标出 |
| **有没有 try/except 把异常吞成通过？** | **没有** | 见下 |

**全部 try/except 清点（`grep` 结果，共 4 处）：**

| 行号 | 上下文 | 是否可能造成假通过 |
|---|---|---|
| L65-67 | `is_unordered` 读 `.eko` 失败 → `return False` | **否**。退回「有序比对」= 更严 |
| L103-106 | `run_one` 捕获 `TimeoutExpired` → 返回 `"TIMEOUT"` | **否**。TIMEOUT 是失败态（L177-178），`--target both` 下还会打印（L202-204） |
| L165 / L181 | `try/finally` 做产物清理 | **否**。结果在 try 内算完，`ignore_errors=True` 不会抛 |
| — | **无裸 `except:`、无 `except Exception`** | — |

**其他两项排除空断言的可能：**
- **72 个 golden 无一为空或纯空白**（实测）。否则「程序不输出 + golden 为空」会静默通过。
- **unordered 标记只加在 2 个用例上**：`test_goroutine.eko`、`test_coroutine_args.eko`
  （均为第 1 行的注释）。两个都是真并发用例，用得恰当，没有滥用来放宽断言。

### 2.2 但有两个真实缺陷

#### 【P1】38 个用例被静默跳过，汇总行不提示

```python
# run_all_expected.py:149-150
names = sorted(f for f in os.listdir(HERE)
               if f.endswith(".eko") and os.path.exists(os.path.join(HERE, f[:-4] + ".expected")))
```

`test/` 下有 **110 个 `.eko`，只有 72 个 `.expected`**。
**38 个 `.eko` 因缺 golden 被静默排除**，没有任何 warning，汇总行仍然打
`==== 72 cases: 71 passed ... ====` —— 读起来像「全套件就这些」。

实测这 38 个的成分：

| 类别 | 数量 | 说明 |
|---|---|---|
| 名字像正式用例但无 golden | **20** | `test_closure` `test_go_features` `test_net_concurrent` `test_ir_basic` `test_ir_func` `test_range2` `test_range_simple` `test_short_decl` `test_simple_add` `test_colon_assign` `test_int` `test_int2` `test_int_str` `test_int_val` `test_var` `test_defer_min` `test_ast` `test_ast2` `test_bad` `test_bad_bare` |
| 明显是草稿/探针 | 18 | `cmp` `debug` `g` `gc_churn` `gc_oom` `ifx` `min2` `min3` `rec` `simple` `func_demo` `func_full` `probe_speed_*`(5) `probe_map_member` |

**这 38 个并非完全没被验证** —— `native_diff.py:357-358` 扫全部非下划线 `.eko`（110 个），
所以它们受「VM vs native」这条轴保护。但那条轴**两端错得一样就放行**（框架自己在
`run_all_expected.py:9-14` 写明了这一点），**没有 golden 就没有独立参照物**。

项目里已经有人意识到了这个缺口并写了第三个工具 `diff_backends.py` 来补，
但它第 9-11 行记的数字是「71 个 golden / 91 个 `.eko`」，
**现在已经是 72 / 110 —— 缺口从 20 扩大到 38，且工具里的数字没更新。**
另外它 L290-291 只收 `test_` 前缀，那 19 个非 `test_` 前缀的文件它也不管。

#### 【P2】`--only` 拼错 = 退出码 0 的静默绿灯

```python
# run_all_expected.py:154
if not names:
    print("没有匹配的用例"); sys.exit(0)     # ← 0
```

实测：
```
$ python test/run_all_expected.py --only zzz_nonexistent
没有匹配的用例
退出码 = 0
```

**零用例运行被记成成功。** 接进 CI 的话，`--only` 打错一个字符就是一片绿。
对比同文件 L147 的 `sys.exit(2)`（找不到 ekoc）—— 同一个脚本里两种缺失，
一种退 2 一种退 0，不自洽。

#### 【P2】`EKO_BIN` 让「通过」依附于具体二进制

```python
# run_all_expected.py:38
EKO = os.environ.get("EKO_BIN") or os.path.join(ROOT, "interpreter", "ekoc.exe")
```

环境变量可把被测编译器换成任意二进制。这在共享工作区是必要的
（`ekoc.exe` 常被别人占用），但意味着**「71 通过」这句话必须附带「用哪个二进制跑的」才成立**。
`diff_backends.py:303-309,472-477` 做了 sha256 指纹前后对比并报告换入，
**`run_all_expected.py` 没有**。历史记录里出现过「拿共享 `ekoc.exe` 当基线」
导致把已修好的现象写成待修缺陷的事（13 步文档 §20）。

### 2.3 顺带修正：背景里那条假设不成立

> 背景称：「所有历史测试只覆盖 VM 后端」「VM 与 native 逐行一致这个核心不变量**至今零验证**」。

**实测不成立。** `run_all_expected.py --target both` 全量 72 例结果：

```
  both-ok    69
  vm-only     2      test_chan_type.eko, test_channels.eko   （native 后端不支持）
  vm-bad      0
  both-bad    1      test_struct_decl.eko                   （VM golden 不符 + native PARSE-GAP）

==== 72 cases: 69 both-ok / 3 need attention ====
```

即 **69 个用例在 VM 与 native 上都对同一份 golden 通过** —— 这是「两端同时偏离 golden」也能抓到的轴，
正是 `run_all_expected.py:9-14` 所说 `native_diff.py` 结构上覆盖不到的那条。

「native 慢所以一直没跑」这个理由在今天已经不成立（实测全量约 4-8 分钟，一次性成本）。

---

## 3. 特性覆盖表

普查方法：对 `test/` 下全部 110 个 `.eko`，**先剥掉整行注释**再匹配（避免「注释里提到语法」
被算成覆盖），分「有 golden」与「仅差分保护」两列。

### 3.1 零覆盖特性（连 VM-vs-native 都没有）

| 特性 | 用例数 | 说明 |
|---|---|---|
| **`panic(v)`** | **0** | ⚠️ **文档声称可用**（`语言技术文档.md:542`），实测 `test/` 下 110 个文件一次都没调用。`test_delete.eko:5` 里的 `panic` 出现在**注释**里（列举不支持的特性） |
| **`cap()`** | **0** | `语言技术文档.md:484` 列为容器能力 |
| **`input()`** | **0** | ⚠️ **文档声称可用**（`语言技术文档.md:543`） |
| **`recover()`** | **0** | 文档称不可用 —— **这一项零覆盖是正确的** |

`test/coverage_audit.py` 独立跑出同样结论（`panic 0` / `cap 0` / `interface 0`），互为印证。

**`panic` 与 `input` 是文档声称可用、实际零测试的特性** —— 这是覆盖表里最值得修的两行，
因为「声称可用 + 零验证」意味着**任何回归都不会被发现**。

### 3.2 完整覆盖表

| 特性 | 有 golden | 仅差分 | 备注 |
|---|---|---|---|
| 递归 | 14 | 5 | |
| 字符串运算 | 15 | 3 | |
| float | 14 | 1 | 另 10 条 `test_unit*` 独立算出 |
| 嵌套 func（闭包形态） | 13 | 2 | ⚠️ 见 §3.3 |
| 三段 `for` | 11 | 0 | |
| `append` | 9 | 1 | |
| `has` | 9 | 0 | |
| `for range` | 7 | 2 | |
| `x++` / `x--` | 7 | 0 | |
| 复合赋值 | 7 | 2 | |
| int 截断除法 | 6 | 0 | 另 100 条 `test_unit04` 独立算出 |
| 类型转换 | 6 | 4 | |
| `break` / `continue` | 5 / 6 | 1 / 1 | |
| `go` 语句 | 4 | 1 | |
| `switch` | 4 | 2 | |
| `defer` | 3 | 0 | |
| **方法派发 / `class`** | **3** | 1 | ⚠️ 见 §3.3，**只有一个用例真正调用方法** |
| `import` | 2 | 0 | |
| 切片 `s[a:b]` | **2** | 0 | 偏薄 |
| 多返回值 `return a,b` | 2 | 0 | |
| 三元 `?:` | 2 | 0 | |
| `chan` | 2 | 0 | |
| `struct` | **1** | 0 | 且该用例当前红 |
| **`delete`** | **1** | 0 | ⚠️ 偏薄 |
| **`cap` / `panic` / `input` / `recover`** | **0** | **0** | ⚠️ 见 §3.1 |
| `interface` / `select` / `try-catch` | 0 | 0 | ✅ 正确（文档称未实现） |

### 3.3 三个「有测试但没测到点」的洞

#### （a）方法派发：只有一个用例真正调用方法

全仓只有 3 个用例声明了真正的 `class`（`^\s*class\s+\w+\s*\{`）：

| 用例 | class 数 | 是否调用方法 |
|---|---|---|
| `test_class_map.eko` | 1（`class Counter`） | ❌ **不调用**。方法体写完就 `print("class-ok")` |
| `test_t7a.eko` | 1（`class Counter`） | ❌ **不调用**。用的是 `var c = {"count": 10}` 普通 map |
| `test_state_machine.eko` | 11 | ✅ 第九部分真正调用 |

前两个是 init（09-23）就有的，**早于方法实现**。在 `class` 还是空壳的年代，
「声明 class 不崩」就是它们能断言的全部 —— 当时是**充分的**。
方法落地后它们仍然通过，但**通过的内容已经退化**：方法派发的 golden 覆盖
**全部来自 `test_state_machine.eko` 的第九部分**，一个用例的一个段落。

（附注：这两份 golden 来自 init 且至今未被更新，说明**方法实现没有触发这两个用例的 golden 变化**
—— 这本身是个正面信号，但也意味着它们现在基本是「永不失败」的占位。）

#### （b）闭包：专门命名的用例没有 golden

`test_closure.eko` 存在，**没有 `.expected`**。闭包只被
`test_vm_fixes` / `test_lang_fixes` / `test_native_gaps` / `test_state_machine`（方法即带 self 的嵌套函数）间接覆盖。
唯一的直接覆盖来自 `test_vm_fixes` 里的合并冒烟。

#### （c）断言强度：几个「1 条断言」的用例

| 用例 | 源码行 | `print` 处数 | golden 行 | 问题 |
|---|---|---|---|---|
| `test_net` | 33 | **1** | 1 | 只断言 `len(echo) == 9`。**数据错但条数对，抓不到** |
| `test_sample` | 8 | 1 | 1 | |
| `test_simple` | **1** | 1 | 1 | 一行源码对一个 golden |
| `test_g` | 3 | 2 | 2 | |

`test_net` 是 socket 回显测试，**只查条数不查内容**，作为回归测试基本无效。

---

## 4. 缺陷清单

| # | 级别 | 缺陷 | 证据 |
|---|---|---|---|
| **1** | **P1** | **38 个 `.eko` 静默不跑**，汇总行 `72 cases` 让人误以为这就是全套件 | `run_all_expected.py:149-150` + 实测 110 vs 72 |
| **2** | **P1** | **61/72 个 golden 来源不可判定**，且存在一条命令即可覆盖 golden 的零复核路径 | `mkexpected.py:45-48`、`gen_expected.py:20-24`；git 仅 4 个 commit 无粒度 |
| **3** | **P1** | **`panic()` / `input()` 文档称可用但零测试** | `语言技术文档.md:542,543` vs `test/` 实测 0 命中 |
| **4** | **P2** | `--only` 拼错 → 零用例 → **退出码 0** | `run_all_expected.py:154`，实测 exit=0 |
| **5** | **P2** | `test_struct_decl` 当前红，且差异是系统性的（注入名为 `int`/`str` 的伪字段；`new` 与声明两条路径还不一致） | `--target both` 实测 17 行不一致 |
| **6** | **P2** | 方法派发只有一个用例真正覆盖；两个老 `class` 用例只测「声明不崩」 | `test_class_map.eko` L25-31、`test_t7a.eko` L15-21 |
| **7** | **P2** | `test_closure.eko` 无 golden；`test_net` 只有 1 条断言 | 实测 |
| **8** | **P3** | `run_all_expected.py` 无二进制指纹记录（`diff_backends.py` 有），`EKO_BIN` 可换被测编译器 | `run_all_expected.py:38` vs `diff_backends.py:303-309` |
| **9** | **P3** | `mkexpected.py` 无参模式路径 bug（`test/test/` 不存在） | `mkexpected.py:67-70` |

### 关于第 5 条的定性

题面说「struct 那条线正在改 golden 和 parser」，所以**当前红是进行态，不该记成回归**。
但需要指出一点：**golden 与 `.eko` 是在 `8dd758b`(14:42) 同一个 commit 里一起被替换的** ——
从 `st-1 1` 系列换成 `s1-decl` 系列。替换之后，`struct` 相关的历史文档
（`语言技术文档.md:487` 写「字段读到 `0` 而非声明值」）已与新 golden 不符。
**这次替换把「golden 抓 bug」变成了「golden 描述目标」**，两者都需要，但文档没跟上。

---

## 5. 建议（按性价比排序）

1. **给 golden 加来源标记。** 在 `.expected` 首行加一行注释
   （如 `// provenance: hand-written | generated-by gen_expected.py @ <commit>`），
   并在 `run_all_expected.py:168` 读入后校验。这样 61 个不可判定项立刻变成可判定项。
   成本：改一个读取函数。收益：这个问题以后**结构上不会再出现**。

2. **把「无 golden 的 `.eko`」显式报出来。** 在 `run_all_expected.py:154` 附近统计并打印
   「N 个用例因缺 golden 未运行」，并让退出码在 N>0 时非 0（或至少打印到 stderr）。
   一行改动，直接堵住缺陷 1。

3. **`--only` 无匹配时 `sys.exit(2)`**，与 L147 的 ekoc 缺失保持一致。堵住缺陷 4。

4. **给 `panic` / `input` 各补一个 5 行用例。** 两个「声称可用 + 零验证」的特性，
   任何回归现在都是静默的。

5. **合并 `test_class_map` / `test_t7a` 的 class 段为真正的派发测试**，
   或直接删除 —— 保留一个「声明不崩」的占位对回归没有贡献价值。

---

## 6. 复核方法（便于他人重现）

```powershell
cd C:\poject\litematica-preview\ekolang

# 1) golden 来源：全部 4 个 commit，无「加用例+golden」粒度
git log --format='%h %ad %s' --date=format:'%m-%d %H:%M'
git log --diff-filter=A --format='%h' -- test/<name>.expected

# 2) 抓取机制存在（零复核步骤）
#    test/mkexpected.py:45-48   io.open(out,'wb').write(v.stdout)
#    test/gen_expected.py:20-24 同上

# 3) 38 个用例静默跳过
(Get-ChildItem test -Filter *.eko).Count        # 110
(Get-ChildItem test -Filter *.expected).Count   # 72
#    对照 run_all_expected.py:149-150

# 4) 假绿通道
python test\run_all_expected.py --only zzz_nonexistent; $LASTEXITCODE   # 0

# 5) 两端一致性（背景假设「零验证」不成立）
python test\run_all_expected.py --target both        # 69 both-ok / 2 vm-only / 1 both-bad

# 6) 零覆盖特性
python test\coverage_audit.py                        # panic 0 / cap 0 / interface 0

# 7) struct golden 是手写的（与实现相抵触）
python test\run_all_expected.py --target both --only test_struct_decl
```

> 本次核查未使用 `EKO_BIN`，跑的是共享 `interpreter/ekoc.exe`。
> §2.1、§2.3 的数字对应该二进制在核查时刻的状态；共享二进制会被别的 session 换掉，
> 引用时请连时间一起看（缺陷 8 说的正是这个问题）。
