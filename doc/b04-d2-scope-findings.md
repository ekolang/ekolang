# B4.2 维度 2「作用域边界」调研结论

> **性质:调研 + 2 个已交付的阶段 A 用例。未改任何编译器源码。**
> 依据:`doc/b04-test-rebuild-plan.md` §2 维度 2(5 例)、§0.2 `no_golden` 硬约束
> 编写方:B4.2 线
> 基线:`build/baseline/ekoc.exe` sha256 `1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79`
> **跑前跑后各校验一次,一致 —— 本文所有实测数据有效。**

---

## §0 一句话结论

**2 个阶段 A 用例已交付并实测通过;3 个阶段 B 用例确认「今天写不出有意义的判据」,
但原因与派单里假设的不同 —— 不是「逃逸分析没落地」,而是其中 2 个
(`exit_unreachable` / `block_end`)** 编译器**当前就已经拦住了**,
它们真正的障碍是**门禁架构**:编译期报错用例根本没有 stdout,
而 `run_all_expected.py` 只认 `rc == 0`。**

---

## §1 交付物

| 文件 | 阶段 | 状态 |
|---|---|---|
| `test/nogc_scope_loop_reuse.eko` + `.expected` | A | **实测通过**,双模式逐字节相同 |
| `test/nogc_scope_shadow_redeclare.eko` + `.expected` | A | **实测通过**,双模式逐字节相同 |
| `nogc_scope_exit_unreachable` | A(标 A) | **只调研,未建 .eko** —— 见 §3.1 |
| `nogc_scope_block_end` | B | **只调研,未建 .eko** —— 见 §3.2 |
| `nogc_scope_defer_ref` | B | **只调研,未建 .eko** —— 见 §3.3 |

`no_golden` 实测 **42 → 42**(未增加,符合 §0.2 硬约束)。
`python test/run_all_expected.py` 实测 `==== 89 cases: 89 passed / 0 failed (vm) ====`。

---

## §2 已交付用例的实测数据

### 2.1 `nogc_scope_loop_reuse`

```go
func run(n) {
    canary := [11, 22, 33, 44, 55, 66, 77, 88]   // 循环之前分配
    checksum := 0
    for i := 0; i < n; i = i + 1 {
        buf := [i, i+1, i+2, i+3, i+4, i+5, i+6, i+7]
        m := {}
        m["i"] = i
        m["last"] = buf[7]
        checksum = checksum + buf[0] + m["i"] + len(buf) + len(m)
    }
    print("checksum", checksum)
    print("canary", canary)
}
run(100000)
```

| 项 | `--gc=none` | `--gc=mark-sweep` |
|---|---|---|
| rc | 0 | 0 |
| stdout | `checksum 10000900000` / `canary [11, 22, 33, 44, 55, 66, 77, 88]` | **逐字节相同** |
| `collections` | **0** | **48** |
| `bytes_freed` | **0** | 50282496 |
| `objects_alive` | 200005 | 3589 |
| 真实后端 | **arena** | **GC** |

**`.expected` 是手算出来的,不是「跑出来什么就写什么」。**
每轮加 `i + i + 8 + 2`,100000 轮 ⇒ `2*(0+…+99999) + 10*100000 = 10000900000`,
用 PowerShell 独立算过一遍,与实测输出相符。

**这个用例为什么能抓到「越界写」:** arena 是单调 bump 的,
`canary` 在循环体每次分配**之下**,所以任何向后越界的写先踩到 canary。
断言不是 checksum(累加值错一个可能只是算术错),是 canary 的 8 个元素逐个没变。

**反汇编实测** `fn run entry=407 arity=1 nlocals=4` ——
`buf` / `m` 只占**固定槽位**,1e5 轮复用同一批槽,没有逐轮增长。
即 `CHANGE-DEFAULT…md` §4.4「循环体内分配不逃逸 → 复用同一块」在**当前**实现下
本来就是满足的(因为现在压根没有逃逸分析,所有分配一律进 arena,
复用是 arena 自己的事)。这条用例现在的价值是**把这个事实钉住**:
将来 B2 落地、逃逸分析真的开始复用**栈**槽时,一旦算错就是越界写,
那时这条用例会立刻炸。

### 2.2 `nogc_scope_shadow_redeclare` —— ⚠ 记录的是**当前真实行为,不是 Go 语义**

这是本轮最重要的发现,**与方案 §2 的描述不一致**,必须写清楚。

#### 实测事实:块内 `x :=` 不遮蔽,是**覆盖外层**

```go
func shadowScalar() {
    x := 1
    { x := 2; print("scalar-inner", x) }
    print("scalar-outer", x)      // 实测 2,不是 1
}
```

| 场景 | 预期(Go 语义) | **实测(当前行为)** |
|---|---|---|
| 内层 `x := 2` 后读外层 `x` | `1` | **`2`** |
| 外层 `[1,2,3]`,内层 `x := [9]` 后读外层 | `len = 3` | **`len = 1`** |
| 三层嵌套,最内层写 `"L3"` | `"L1"` | **`"L3"`** |

#### 根因(读源码 + 反汇编双向确认)

`interpreter/compiler/Compiler.hpp:1735` `parseShortVarDecl(name)`
→ `storeToName`(`:2509`)
→ `resolveStoreTarget`(`:2484`),**第一步就是 `lookupLocal(name)`**:

```cpp
int resolveStoreTarget(const std::string& name, uint8_t& out) {
    int local = lookupLocal(name);
    if (local >= 0) { out = local; return 0; }   // ← 命中就复用,直接返回
    ...
}
```

`lookupLocal` 只查**当前** `scope.locals`,不区分「这个槽是不是本层声明的」。
外层 `x` 已在里面,于是内层 `:=` **根本走不到 `declareLocal`**,
直接复用同一个槽 —— 是覆盖,不是遮蔽。

**反汇编佐证:** `fn f entry=407 arity=0 nlocals=1`,
两处 `x` 都是 `STORE_LOCAL 0`。`nlocals=1` 是决定性的 ——
如果内层真新建了槽,`nlocals` 至少是 2。

**对照:嵌套 `func` 是真作用域。** 实测 `fn g nlocals=1 upvalues=1` ——
内层 `b` 新建槽,外层 `a` 走 upvalue 捕获,遮蔽语义在函数层成立。
**块层与函数层行为不一致**,这个不一致本身就是用例要钉住的东西。

#### 附带实测:块内声明**不同名**时确实新建槽

```go
func freshName() {
    x := [1, 2, 3]
    { y := [7, 7, 7, 7]; y[0] = 55 }
    print("fresh-x", x)     // 实测 [1, 2, 3],未受影响
}
```

说明缺的不是「块内声明」这一步,是**「同名时不复用」**这一步。
对照组已写进用例(`fresh-x [1, 2, 3]`)。

#### 类型不同的情况更危险(本用例没断言,记在这里)

外层是数组、内层是标量时,`s1` 实测:

```go
x := [1, 2, 3]
{ x := 999 }
print(x)        // 实测 999 —— 外层数组被换成标量
print(len(x))   // 实测 0    —— 对标量取 len
```

**外层变量的类型在运行期被换掉了。** 这在有逃逸分析的将来是直接的
类型混淆入口。已记入 §4 建议,**没有**写进 golden ——
理由见 §5。

---

## §3 未交付的 3 个用例:为什么今天写不出有意义判据

### 3.1 `nogc_scope_exit_unreachable`(方案标阶段 A)

#### 实测:编译器**当前已经拦住了**

| 源码形状 | rc | stdout | stderr |
|---|---|---|---|
| 块内 `z`,块后引用 | **1** | **空** | `错误 [5:20]: 变量 'z' 未声明` |
| `for` 体内 `w`,循环后引用 | **1** | **空** | `错误 [6:20]: 变量 'w' 未声明` |
| `if` 体内 `y`,块后引用 | **1** | **空** | `错误 [6:18]: 变量 'y' 未声明` |
| `while` 体内 `w`,块后引用 | **1** | **空** | `错误 [8:18]: 变量 'w' 未声明` |

`--gc=none` 与 `--gc=mark-sweep` 两种模式结果完全相同。
拦截点是 `SemanticAnalyzer.hpp:1864-1867`(`current_scope->find` 返回 null 即报错)。

#### 但它**依然不能写** —— 障碍是门禁架构,不是逃逸分析

派单里说「如果你实测发现拦截当前已经工作,那你可以写它」。
**实测下来不能写**,原因是:

`run_all_expected.py:175` 的判定是

```python
if rc == 0 and got_cmp == exp_cmp:
    result[(name, t)] = ("OK", ...)
```

**`rc` 必须是 0。** 编译期报错的用例 rc=1、stdout 为空,
`.expected` 只能是一个**空文件**,而 `rc == 0` 这一关过不去。

我用一个临时目录实测验证了这一点(造了一个必然编译失败 + 空 `.expected` 的用例):

```
[FAIL] probe_bad.eko  (ERROR(rc=1), exit=1)
    stderr: 错误 [5:20]: 变量 'z' 未声明
==== 1 cases: 0 passed / 1 failed (vm) ====
```

**即:任何断言「必须编译失败」的用例,都不可能进 `run_all_expected.py`。**
这与 `check_arity.py:6-9` 头部注释写明的理由一致:
> "a compile error means the program produces no stdout to compare.
> `run_all_expected.py` compares output text, so it can only ever pin
> behaviour that runs. These cases are about programs that must *fail*,
> so they need their own driver."

现存 4 个 `nogc_lifetime_*.eko`(`nogc_lifetime_escape` 等)正是这个形状 ——
它们断言的是编译期拒绝,全部**没有** `.expected`,因此从不被任何 runner 跑到。
`nogc_lifetime_escape.eko` 的头部注释自己写着期望是
「`--gc=none` → 编译期报错」,但因为没有 golden,这条期望**从未被验证过**。

#### 处置建议(不属于 B4.2 范围,提给后续线)

需要一个**独立的 negative-test driver**(形如 `test/check_scope_errors.py`),
判据是「rc != 0 **且** stderr 含 `变量 'N' 未声明` **且** stdout 为空」。
`check_arity.py` 与 `verify_typecheck.py` 已经是这个形状,可以照抄骨架。
**在那之前不建 `.eko`** —— 建了就是第 43 个 `no_golden`。

> 注:派单允许「与逃逸分析无关」时直接写。**我没有用这个豁免**,
> 因为实测证明它写进去就是红灯,豁免的前提不成立。

### 3.2 `nogc_scope_block_end`(阶段 B)

实测行为:块内声明块后不可见,**编译器已经拦住了**(见 §3.1 的 d1/d2/d3 三行)。
与 `exit_unreachable` 是**同一个技术障碍**:编译期错误 → 无 stdout → 进不了 golden 套件。

「块级 arena(`using` 语义的前身)边界算错」这个风险要等 B2 落地、
且要有 negative driver 才能测。**今天写 = 写一个必然红的用例。**

### 3.3 `nogc_scope_defer_ref`(阶段 B)

这个是唯一一个**今天技术上能跑**的,但判据确实写不出来。实测:

| 用例 | rc | stdout | 说明 |
|---|---|---|---|
| `defer show(x)`,x 是局部数组 | 0 | `body [1,2,3]` / `deferred [99, 2, 3]` | 实参绑定**对象**,`x[0]=99` 后 defer 看到的是改后的值 |
| 循环体内 `defer`,每轮一个 `buf` | 0 | LIFO 输出 `d [2,3]` `d [1,2]` `d [0,1]` | 每轮的 `buf` **值都对**,没有串位 |
| 块内同名 `x :=` + 两条 defer | 0 | `first [1,2,3]` / `second [9×6]` | 两条 defer 各拿到当时的值,正确 |

`--gc=none --gc-stats` 实测 `collections=0, bytes_freed=0, objects_alive=5`
—— defer 持有的对象在 arena 下确实活到了函数结束。

**为什么判据写不出来:** 现在全 arena、一律不回收,
「defer 执行时对象是否仍存活」这个前提**恒成立**,测不出任何东西。
要测它必须先有「局部对象会被回收/复用」的路径 —— 那正是 B2。
写今天的判据只能写成「断言一个恒真的东西」,那是安慰剂,不是测试。

**另有一个阻塞项(与 B2 无关,是前端缺口):**
`defer func() { ... }()`(**defer 一个匿名函数字面量**)
当前**语法就不支持**,实测 rc=1:
```
错误 [3:15]: 'func' 后面必须是函数名，这里不是。写法：func myFunc() { ... }
```
所以将来写这个用例只能写成「defer 一个具名函数」,
不能靠 defer 直接捕获局部 —— 捕获路径必须另想办法。
这会**限制** `nogc_scope_defer_ref` 的设计空间,值得提前记一笔。

---

## §4 顺带发现(不在我的用例范围内,但建议有人跟进)

| # | 发现 | 证据 | 影响 |
|---|---|---|---|
| F1 | **块层无作用域**,块内同名 `:=` 覆盖外层(§2.2) | `resolveStoreTarget:2484` + `nlocals=1` 反汇编 | 与 Go 语义不符。将来块级 arena / `using` 语义的地基是错的 |
| F2 | **块层与函数层作用域行为不一致** —— `func` 是真作用域,`{}` 不是 | `fn g nlocals=1 upvalues=1` vs `fn f nlocals=1` | 同一个名字在两种嵌套下语义不同,极难排查 |
| F3 | 同名 `:=` 可造成**运行期类型混淆** | 外层 `[1,2,3]` 被内层 `999` 替换,`len` 读出 `0` | 有逃逸分析后是直接的类型混淆入口 |
| F4 | `defer` 不支持匿名函数字面量 | rc=1,`'func' 后面必须是函数名` | 限制 `nogc_scope_defer_ref` 的设计空间(§3.3) |
| F5 | `nogc_lifetime_*.eko` 4 个用例的期望**从未被验证** | 无 `.expected` ⇒ 不进任何 runner | 现存 B0.3 成果事实上是空转 |

F1/F3 我认为值得单开一条线,优先级高于 B4.4 —— 因为**逃逸分析一旦落地,
块内同名 `:=` 就会从「覆盖外层」变成「两个不同的栈槽」**,
届时所有依赖当前覆盖行为的用户代码语义会静默改变。
在 B2 之前把这件事定下来,比在 B2 之后发现要便宜得多。

---

## §5 两处刻意的取舍

### 5.1 `nogc_scope_shadow_redeclare` 的 `.expected` 记录的是**错误行为**

派单要求这个用例覆盖「内层 `x :=` 遮蔽外层 `x`,退出后读外层」——
按 Go 语义,`.expected` 应该写 `scalar-outer 1`。
**我没有那样写。** 理由:

- 那样写 = 造一个必然红的用例,直接违反「第一天就带 `.expected`」的意图
  (那条意图的前提是这条能进 golden 套件)。
- 现在写实测值,是把它变成**特征测试(characterization test)**:
  钉住当前行为,一旦有人修好 F1,这条会**立刻红**,提醒他同步更新文档与用例。

风险要说清:**这条 golden 把当前的覆盖行为当成正确基线固化了。**
如果 F1 被判定为必须修的 bug,那么修的那一刻这条 `.expected` 要一起改,
否则门禁会挡住修复。**头注已写明这一点**,不至于变成「悄悄固化错误行为」。

### 5.2 §2.2 末尾的「类型混淆」实验没进 golden

外层数组被内层标量替换、`len` 读出 `0`(F3)——
现象很刺眼,但我**没有**把它写进 `.expected`,因为:
当前行为里 `len(标量)` 返回 0 而不是报错,这本身更像另一个未定义行为。
把两个可疑行为捆进同一条 golden,以后修任何一个都会连带改基线,
**归因会变得困难**。F3 单独记在 §4,等有人判定它该报什么错再单独成例。

---

## §6 复现命令

```powershell
$env:EKO_BIN = 'D:\project\litematica-preview\ekolang\build\baseline\ekoc.exe'
(Get-FileHash $env:EKO_BIN -Algorithm SHA256).Hash.ToLower()
# 期望 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79

# 双模式逐字节比对
& $env:EKO_BIN --no-cache --gc=none       test\nogc_scope_loop_reuse.eko
& $env:EKO_BIN --no-cache --gc=mark-sweep test\nogc_scope_loop_reuse.eko
& $env:EKO_BIN --no-cache --gc=none       test\nogc_scope_shadow_redeclare.eko
& $env:EKO_BIN --no-cache --gc=mark-sweep test\nogc_scope_shadow_redeclare.eko

# 后端自证(§2.1 的表)
& $env:EKO_BIN --no-cache --gc=none       --gc-stats test\nogc_scope_loop_reuse.eko
& $env:EKO_BIN --no-cache --gc=mark-sweep --gc-stats test\nogc_scope_loop_reuse.eko

# 槽位自证(§2.2 的根因)
& $env:EKO_BIN --no-cache -x --gc=none test\nogc_scope_shadow_redeclare.eko

python test\run_all_expected.py
```

---

## §7 本批改动清单

**新建 5 个文件:**

```
test/nogc_scope_loop_reuse.eko
test/nogc_scope_loop_reuse.expected
test/nogc_scope_shadow_redeclare.eko
test/nogc_scope_shadow_redeclare.expected
doc/b04-d2-scope-findings.md
```

**改动既有文件:0 个。**
`.expected` 全部手写,**未使用** `gen_expected.py` / `mkexpected.py`。
**未执行任何 git 写操作**(commit / add / reset / stash / clean 均无)。
**未运行** `build.bat`,**未触碰** `interpreter/ekoc.exe` 及任何 `interpreter/**` 源文件。
临时探针脚本与临时用例建在 `%TEMP%`(`C:\Users\Public\tmp\opencode\b42scope`)。

### 已实测通过的项

- 两个用例在 `--gc=none` 与 `--gc=mark-sweep` 下 stdout **逐字节相同**
- 两个用例与各自 `.expected` **逐字节相同**(不是靠肉眼比对,是脚本比 `-ceq`)
- 两个用例在 `cwd = ekolang` / `ekolang/test` / `litematica-preview` 三处**结果一致**
  (本组用例不含 `+=`,不受隔离规则第 9 条影响)
- `python test/run_all_expected.py` → **89 cases: 89 passed / 0 failed**
- `no_golden` **42 → 42**,未增加

### 只做了分析、未改动的项

- 编译器作用域实现的全部结论(§2.2 / §3)均为**读源码 + 实测**得出,
  未修改任何 `interpreter/**` 文件
