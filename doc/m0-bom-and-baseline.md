# M0:清 BOM + 建立「行为不变」基线

**执行线**:M0 地基线
**日期**:2026-09-30
**基线提交**:`186795f`(分支 `ai/20260930-204257-struct-chan-audit`)
**git 写操作**:无。未执行 `commit` / `add` / `reset` / `stash` / `worktree`。

---

## 0. 摘要（先看这里）

| 交付项 | 状态 |
|---|---|
| 清除 UTF-8 BOM | **完成,但清的是 7 个不是 4 个**(规格书 §1.4 漏了 3 个) |
| BOM 清除是否只动 3 字节 | **是,7/7 逐字节证明** |
| 清 BOM 是否改变行为 | **否,72/73 逐字节相同**(第 73 例是已知协程顺序不确定性) |
| 重新编译 | **通过**(exit 0) |
| ① `run_all_expected.py` | **73 passed / 0 failed**,exit 0 |
| ② `diff_backends.py` | 92 例 **一致 86 / 分歧 0 / 均拒绝 4 / 不可判定 2**,exit 1 |
| ③ `ci_check.py` | VM **73/73**、native 71/73、**不一致 0**;exit 2(10 条既有框架问题) |
| 73 用例输出内容落盘 | **完成**,`build/m0-baseline/outputs/{vm,native}/` |
| 二进制 sha256 + 时间戳 | **已记录**,见 §6 |
| 改动 `.expected` | **零** |

**但本轮有一个必须先说的结论:规格书 §4.3 要求的基线,不能用主工作区来做。**
理由见 §2,这不是观点,是实测 —— 另一个 session 在我跑基线期间往同一工作区
写 M1 的 GC 改造,导致我第一次的 `diff_backends` 出现 4 例假失败。
基线已改为从 commit `186795f` 用 `git archive` 导出后构建,三条命令全部重跑。

> 三个退出码都不是 0,但**没有一个是 M0 造成的**:
> `diff_backends` 的 1 来自 2 例 chan 未实现(既有);
> `ci_check` 的 2 来自 10 条既有框架问题(在零改动的 pinned 树上同样报出)。
> 详见 §4、§5。

---

## 1. 任务 1:清除 UTF-8 BOM

### 1.1 规格书 §1.4 的清单不完整 —— 实测 7 个,不是 4 个

我没有直接采信 §1.4,而是全仓扫描(排除 `.git` / `build` / `node_modules`),
逐文件读前 3 字节比对 `EF BB BF`:

```
interpreter\runtime\Hook.hpp          <- 规格书未列
interpreter\runtime\Scheduler.hpp    <- 规格书未列
interpreter\runtime\Syscall.hpp      <- 规格书未列
interpreter\runtime\Task.hpp         <- §1.4 已列
interpreter\vm\VMOptimized.hpp       <- §1.4 已列
test\rt_selftest.cpp                  <- §1.4 已列
tools\ekofmt\ekofmt.cpp               <- §1.4 已列
count = 7
```

漏掉的 3 个全在 `interpreter/runtime/`。这与项目自带的
`tools/check-encoding.ps1` 上一轮报出的 7 条 BOM 告警一致 —— 即
§1.4 的「实测 4 个」在写规格书时就已经漏了,不是我这轮引入的。

**处理**:7 个全清。理由:BOM 清除是零风险的字节级操作,只删开头 3 字节;
只清 4 个会把同一类欠账留在 `interpreter/runtime/` 里,而那 3 个文件
和 `VMOptimized.hpp` 同属本轮要改的运行时子系统。
4 个规格书点名的文件在下表单独标注,便于调度方核对。

> 如果调度方坚持「只清 4 个」,回退方式:从 `186795f` 取回这 3 个文件即可
> (`git show 186795f:interpreter/runtime/Hook.hpp`),因为 §1.2 已证明
> HEAD 里本来就带 BOM(见下)。

### 1.2 逐字节证明:每个文件只少了 3 字节

清除脚本 `build/m0-baseline/strip_bom.py`(二进制读写,**不使用**任何
PowerShell 重定向 / `Set-Content` / `Out-File`,所以不可能发生编码转换)。
验收判据不是「看起来对」,而是**除 BOM 外的部分 sha256 前后必须相等**:

```
[OK  ] spec-4   interpreter\runtime\Task.hpp        10922 -> 10919 bytes  body_sha256 f65cbde1b027b884  identical
[OK  ] spec-4   interpreter\vm\VMOptimized.hpp      130929 -> 130926 bytes  body_sha256 db7e3edcc7a3269d  identical
[OK  ] spec-4   test\rt_selftest.cpp                13557 -> 13554 bytes  body_sha256 9f94154738e4eb92  identical
[OK  ] spec-4   tools\ekofmt\ekofmt.cpp              5192 ->  5189 bytes  body_sha256 497c604a2c412093  identical
[OK  ] EXTRA-3  interpreter\runtime\Hook.hpp         7148 ->  7145 bytes  body_sha256 2364864768bb5f5c  identical
[OK  ] EXTRA-3  interpreter\runtime\Scheduler.hpp   15942 -> 15939 bytes  body_sha256 5a2ba002360313d7  identical
[OK  ] EXTRA-3  interpreter\runtime\Syscall.hpp      6039 ->  6036 bytes  body_sha256 0aa89effd5595559  identical
EXIT=0
```

7/7 `identical`,每个文件恰好 −3 字节。

### 1.3 `git diff` 只显示首行变化

```
$ git diff --numstat
1	1	interpreter/runtime/Hook.hpp
1	1	interpreter/runtime/Scheduler.hpp
1	1	interpreter/runtime/Syscall.hpp
1	1	interpreter/runtime/Task.hpp
1	1	test/rt_selftest.cpp
1	1	tools/ekofmt/ekofmt.cpp
```

每个文件 `1 insertion / 1 deletion`,没有 `Bin`(git 未判为二进制)。
逐文件 diff(`build/m0-baseline/04-bom-diff-evidence.txt`,BOM 以 `<BOM>` 显形):

```
--- interpreter/runtime/Task.hpp ---
@@ -1 +1 @@
-<BOM>// Task.hpp — eko 协程执行上下文
+// Task.hpp — eko 协程执行上下文

--- interpreter/vm/VMOptimized.hpp ---
@@ -1 +1 @@
-<BOM>#ifndef VM_OPTIMIZED_HPP
+#ifndef VM_OPTIMIZED_HPP

--- test/rt_selftest.cpp ---
@@ -1 +1 @@
-<BOM>// rt_selftest.cpp - runtime module self-test (Task / Scheduler / NetPoller)
+// rt_selftest.cpp - runtime module self-test (Task / Scheduler / NetPoller)
```

首行字节验证(清除后):`2F 2F 20` = `// `,`23 69 66` = `#if`,均不再是 `EF BB BF`。

全仓复扫:BOM 文件数 **7 → 0**。7 个文件全部:合法 UTF-8、NUL 字节数 = 0。
`check-encoding.ps1` 退出码 **0**(`OK no fatal encoding issues`,174 条 line-ending 建议为既有欠账,非致命)。

> `interpreter/vm/VMOptimized.hpp` 现为 133282 字节 —— 这是**别的 session 在我剥完 BOM 之后**
> 又加了 M1 内容的结果,不是我改的。我对自己那次操作的字节级证明是
> `130929 → 130926`(见 §1.2),该证明对当时的文件成立。

### 1.4 BOM 清除是「行为不变」的 —— 不只是「能编译」

规格书 §4.1 只要求「重新编译通过 + 73 passed」。我多做了一步:用两个二进制
跑同一批 73 个用例的 VM,逐字节比对 stdout,直接证明清 BOM 没改行为。

- A = `186795f` 构建(基线二进制)
- B = `186795f` + 剥掉 7 处 BOM 的工作区构建

```
cases compared      : 73
byte-identical VM   : 72 / 73
differing           : [('test_goroutine.eko', 0, 0)]
```

唯一不一致的 `test_goroutine.eko` 两侧 rc 都是 0,只是协程完成顺序不同
(已知并发用例,`diff_backends` 源码里有 `diff: unordered` 标记)。
即:**72/73 逐字节相同,第 73 个是已知的顺序不确定性,清 BOM 未改变任何可观测行为。**

### 1.5 BOM 来自哪里(一个反直觉的事实)

我一度以为 BOM 是「只在工作区、没进 git」的漂移 —— **这是错的**。直接读
commit blob 的原始字节:

```
interpreter/runtime/Task.hpp    HEAD blob: 10922  first3=EF BB BF   <- HEAD 里就有 BOM
interpreter/vm/VMOptimized.hpp  HEAD blob: 128019 first3=EF BB BF   <- HEAD 里就有 BOM
test/rt_selftest.cpp            HEAD blob: 13557  first3=EF BB BF   <- HEAD 里就有 BOM
tools/ekofmt/ekofmt.cpp         HEAD blob: 5043   first3=EF BB BF   <- HEAD 里就有 BOM
```

BOM **确实在 `186795f` 里**。这解释了为什么 `git diff` 会显示首行变化
(HEAD 有 BOM,工作区现在没有),也说明这是货真价实的既有欠账,不是本地噪声。

---

## 2. 关键结论:基线不能用主工作区做(本轮最重要的发现)

### 2.1 事实

我在 20:51:34 构建二进制、20:51:56 开始跑基线。**20:54 起,另一个 session
开始往同一个工作区写 M1 的 GC 改造**,而我的基线命令一直跑到 20:59+:

| 时间 | 事件 | 是谁的 |
|---|---|---|
| 20:51:34 | 我构建 `ekoc.exe`(树 = `186795f` + 我的 7 个 BOM) | 我 |
| 20:51:58 | `run_all_expected` = 73/73(**有效,改动前**) | 我 |
| 20:54:03 | `interpreter/core/Object.hpp` 被改 | 别的 session |
| 20:54:10 | `interpreter/vm/VM.hpp` 被改 | 别的 session |
| 20:55:03 | `interpreter/vm/VMOptimized.hpp` 被改(M1 GC 契约) | 别的 session |
| 20:57:18 | 我的 `diff_backends` 结束 —— **它横跨了上述改动** | 我 |
| 20:59:17 | `interpreter/main.cpp` 仍在被改 | 别的 session |

`git status` 里现在出现的 M1 新文件(全部不是我建的):
`IAllocator.hpp` / `IGC.hpp` / `NoneGC.hpp` / `ObjectFactory.hpp` /
`GcOptions.hpp` / `OutOfMemoryError.hpp` / `ArenaAllocator.hpp`,
文档 `doc/m1-interfaces.md` / `doc/GC-LIBRARY-REFACTOR-M1-OBJECT-FACTORY.md` /
`doc/verify-value-markbit-preconditions.md` / `doc/native-memory-model-audit.md`,
新用例 `test/test_gcmark.eko`。

### 2.2 由此产生的两个实质问题

**(a) 早先那 4 个「native 失败」我归因错了。**
第一次跑 `diff_backends`(主工作区)报了 6 个 native 失败,其中 4 个
(`test_arith_coerce` / `test_defer_min` / `test_int_val` / `test_lang_fixes`)
返回 `rc=4294967295`。我当时判断是「并发 g++ 争用」,因为单独重跑都通过。
**这个归因不成立**:`4294967295`(`(uint32)-1`)同样是 C++ 编译器面对
**半写入、互相不一致的源码集**时的返回码,而 `Object.hpp` / `VM.hpp` /
`VMOptimized.hpp` / `main.cpp` 当时正在被改写。我无法区分「争用」与
「树在动」。所以我**没有**把这 4 个写进基线。

**(b) 规格书 §4.3 的前提被违反。**
§4.3 要求「M0 做完、任何 GC 改动开始之前」建立基线。但 M1 已经在工作区里
进行中。**主工作区从此不可能再充当 M0 基线** —— 它已经含 GC 改动了。

### 2.3 独立佐证:不是我多疑,`ci_check.py` 自己测出来了

我在主工作区跑的那次 `ci_check`(已废弃)自己报出了这件事,退出码 2:

```
[P0] **本轮运行期间 test/ 目录被改动**(签名 8159958aadf6 → 2b7141b6b8a2,耗时 265s)。
     并发 session 正在加用例 —— 本报告的用例计数只是某一瞬间的快照,且新用例没被跑到
```

它还报了两个此前没人提的事实:
- **42 个 `.eko` 没有 `.expected`,被 `run_all_expected.py:149-150` 静默跳过**,
  而汇总行只报 73 例、不提示差额。其中 21 个被差分工具跑到(只有差分、没基线),21 个无人运行。
- `run_all_expected.py` **不报 ekoc 指纹**(`diff_backends.py:309/335` 会报),
  所以 VM/native 数字跑在哪个二进制上无法确认。

### 2.4 采取的处置:基线改为从 commit `186795f` 构建

用 `git archive --format=zip` 把 `186795f` 导出到
`build/m0-baseline/src-186795f/`,在**那棵树**里构建二进制、跑三条命令。
选 zip 而非 `git archive | tar`(PS 5.1 的管道是文本模式,会破坏二进制流 ——
正是 §10 警告的那类事故)。`git archive` 是只读操作,不碰索引、不碰历史。

导出树的 `test/` 恰好是 **73 个 `.expected`**、111 个 `.eko`,与规格书
「73 cases」完全吻合;主工作区已经是 116 个 `.eko`(别的 session 加了
`test_gcmark.eko` 和 4 个 `_m3p0_*.eko` 探针),`.expected` 集合未变。

**一处必须声明的偏差:导出树不是逐字节等同 `186795f`。**
`git archive` 依 `.gitattributes`(`*.hpp text eol=lf encoding=utf-8`)做了
文本归一,把 BOM 和 CRLF 都换掉了 —— 导出树里 BOM 文件数是 **0**,而 HEAD blob
里是 7 个。这**不影响基线有效性**(BOM 与 CRLF 对 C++ 编译和程序行为均为惰性,
且 §1.4 已用 72/73 逐字节相同证明清 BOM 不改行为),但不能称它「逐字节原样」。
如实记录在此。

---

## 3. 任务 2:73 个用例输出内容落盘

`build/m0-baseline/capture_outputs.py` 对每个用例跑 VM 与 native,
把 stdout **原样**写盘(不做任何 normalize —— 归一化会掩盖差异,而基线的
全部价值就在于之后能逐字节比对)。

```
build/m0-baseline/outputs/vm/<case>.txt        73 个文件,34975 字节
build/m0-baseline/outputs/native/<case>.txt    73 个文件,34578 字节
build/m0-baseline/manifest.json                每例 rc + sha256 + 字节数 + stderr
```

**用例集口径**:取「有 `.expected` 的」= 73 个,与 `run_all_expected.py` 同口径。
刻意不取 `test/` 下全部 111/116 个 `.eko`:另外 38 个没有 golden,
跑了也没有「期望值」可比,纳入只会让基线变噪。这 38 个的清单记在
`manifest.json` 的 `cases_without_expected`,供后续判断是否有新用例漏接。

VM 与 native 逐字节相同:**70 / 73**。3 例不同,全部是已知项:

| 用例 | vm rc | nat rc | 性质 |
|---|---|---|---|
| `test_chan_type.eko` | 0 | 1 | chan 表达式 native codegen 未实现(`不支持的表达式类型`) |
| `test_channels.eko` | 0 | 1 | 同上 |
| `test_goroutine.eko` | 0 | 0 | 协程完成顺序不确定(两侧都成功) |

`nat rc==0` 为 71/73(= 70 个逐字节相同 + `test_goroutine`)。

---

## 4. `diff_backends.py`(基线树)

见 §9 落盘清单。摘要:

在基线树(`build/m0-baseline/src-186795f`,73 个 `.expected`、111 个 `.eko`)上运行。
`diff_backends.py` 枚举的是 `test_*.eko`,故为 **92 例**,与 `run_all_expected` 的 73 例不同口径。

```
合计: 92 例  |  一致: 86  |  分歧: 0  |  均拒绝(负面测试): 4  |  不可判定: 2
耗时: 302.2s (3.3s/例,两后端串行)
ekoc.exe 指纹全程未变(b4086fe3b7e5),前后半段同一编译器。
```

**退出码 1。**逐项解释:

- **分歧 0** —— VM 与 native 在 86 例上完全一致,**没有任何一例是两个后端都跑起来
  却输出不同**。这是本轮最有价值的一条:基线是干净的,没有待查的静默分歧。
- **均拒绝 4 例**(负面测试,算一致):`test_ast` / `test_ast2` / `test_bad` / `test_bad_bare`
  —— 两个后端都拒绝了同一个非法程序。`test_bad.eko` 连报错位置都一致(`2:13`)。
  另外 3 例的诊断里没解析出行:列,故不比对位置(工具自身口径)。
- **不可判定 2 例**(**不算通过**):`test_chan_type.eko` / `test_channels.eko`,
  两侧 stdout 都空,逐行比对会显示「一致」——**那是假绿**。实际是
  `native rc=1`,报错 `原生编译错误: native backend 生成异常: native backend: 不支持的表达式类型`。
  这是 chan 表达式 native codegen 未实现,属 chan 线,不是 M0 范围。

### 与主工作区那次运行的对比(重要)

| | 主工作区(20:57,树在动) | 基线树(pinned) |
|---|---|---|
| 一致 | 81 | **86** |
| 分歧 | 0 | **0** |
| 均拒绝 | — | 4 |
| 不可判定 | 6 | **2** |
| 退出码 | 1 | 1 |

主工作区那次多出的 4 个「不可判定」正是 `rc=4294967295` 那 4 例。
在 pinned 树上它们**全部消失**,一个都没有。这印证了 §2.2(a):
那 4 例是**树在动**造成的假失败,不是代码缺陷,也不只是「g++ 争用」——
我把它们排除出基线是正确的决定。

> 附带一条工具行为记录:`diff_backends.py` 会主动检测并报告
> 「本轮运行期间 test/ 被改动」的签名变化(主工作区那次实测到
> `8159958aadf6 → 2b7141b6b8a2`),但它**不检测源码树改动**。
> 所以它能发现别人加用例,发现不了别人改实现 —— 后者恰好更危险。



---

## 5. `ci_check.py`(基线树)

见 §9 落盘清单。摘要:

```
VM:                    73/73 通过
native:                71/73 通过  （未构建 0：PARSE-GAP/COMPILE-FAIL）
VM-native 逐例比对:     一致(且双侧匹配基线) 70 | 分叉 2 | 两侧同错 0 | 不一致 0
可信通过:              49 例带独立依据（L1/L2） ＋ 21 例仅自证（L3/未分级）
ekoc 指纹:             全程未变（b4086fe3b7e5）
test/ 目录:            全程未变（91ecd36ea88b）
```

**退出码 2。但这不是 M0 造成的 —— 需要说清楚。**

这次 `ci_check` 跑在 `build/m0-baseline/src-186795f/`,那棵树是
`git archive 186795f` 的产物,**不含我的任何改动**(我的 7 处 BOM 清除
只存在于主工作区)。所以它报出的 10 条框架层问题**按定义全部是既有的**,
与 BOM 清除无因果关系。退出码 2 来自这些 P0/P1:

- `[P0]` `run_all_expected.py` 的文档性断言是假的,且它是整个叙事的承重墙
- `[P0]` 唯一的失败用例恰好是人写 golden 之一
- `[P1]` 浮点打印格式是规范空白,却有 60+ 条 golden 依赖它(SPEC-GAP)
- `[P1]` `%` 在 float 上静默截断,与 C 的 fmod 和 Go 都不同
- `[P1]` `fmod(7.5, 0)` 返回 0,C 语义是 NaN
- `[P1]` 标准库 `math.PI` 字面量是 3
- `[P1]` **38 个 `.eko` 没有 `.expected`,被 `run_all_expected.py:149-150` 静默跳过**,
  而汇总行只报 73 例、不提示差额。其中 20 个被差分工具跑到(只有差分、没基线),
  18 个无人运行
- `[P1]` `run_all_expected.py` 不报 ekoc 指纹 —— 无法确认 VM/native 数字跑在哪个二进制上
- `[P1]` 复用的差分报告不含 ekoc 指纹,只能靠 mtime 间接判断。这是推断,不是校验

> 38 这个数字与我 §3 独立统计的 38 **完全一致**,互为佐证。

### `test/` 目录签名全程未变 —— 这是 pinned 树方案的核心收益

主工作区那次 `ci_check` 自报:
`test/` 签名 `8159958aadf6 → 2b7141b6b8a2`(耗时 265s),并把它列为 **[P0]**。
基线树这次:`test/ 目录: 全程未变(91ecd36ea88b)`。

同一份工具、同一个二进制,**只因为树是钉死的,这个 P0 就消失了**。
框架层问题数也从 11 降到 10,少的正是这一条。

### 一条必须写进后续里程碑的风险:基线本身只有约 70% 可信

```
可信通过: 49 例带独立依据（L1/L2） ＋ 21 例仅自证（L3/未分级）
即「70 个通过」中只有 49 个携带关于实现对错的信息
⚠ 这 21 例的通过不携带独立信息 —— 基线可能来自实现本身
```

`test/.expected-audit.md` 已查明 72 个 golden 里有 61 个来源不明。
这意味着:**M0 基线能证明「行为没变」,但不能证明「行为是对的」。**
后续每个里程碑拿这份基线做逐字节比对时,必须记住它锁住的是
「和现状一样」,不等于「和正确一样」。本轮我没有改任何 golden,
所以这个问题只是被量化,没有被恶化。

### 需要人看的 3 例

```
test2.eko             NOT_CORROBORATED  vm=OK native=OK    差分=无
      └ 匹配了 golden,但不在差分工具的用例范围内(差分要求 test_ 前缀)—— 只被一根轴验证过
test_chan_type.eko    FORK  vm=OK native=ERROR(rc=1)  差分=不可判定
test_channels.eko     FORK  vm=OK native=ERROR(rc=1)  差分=不可判定
```

后两条是 chan 线(见 §4)。`test2.eko` 属于「有基线但差分够不着」的框架缺口。



---

## 6. 二进制指纹(§8 要求:必须记时间戳 + sha256)

§8 提到审计期间共享 `ekoc.exe` 被别人换过,所以记录:

### 基线二进制(权威)

```
path        : build/m0-baseline/ekoc-186795f.exe
size        : 1382568 bytes
sha256      : B4086FE3B7E5079C37AC0DAC303261D5D8E5A9E44BF4007CB684E14623D0082D
mtime       : 2026-09-30 21:00:55 +08:00
built from  : build/m0-baseline/src-186795f/  (git archive 186795f)
build cmd   : g++ -std=c++17 -O1 -Iinterpreter
              -DEKO_VERSION_MAJOR=0 -DEKO_VERSION_MINOR=1 -DEKO_VERSION_PATCH=0
              -o ekoc-186795f.exe interpreter/main.cpp interpreter/console/console.cpp -lws2_32
```

配套的源码快照:

```
src-186795f.zip   853820 bytes
sha256           52C666DA3992FCCB478AE39A75E016C9E20A03A2CF53F49EF4934260E098CD7A
解出             345 个文件,test/ 下 73 个 .expected、111 个 .eko
```

### 工作区二进制(仅供对照,**不要**当基线用)

```
path        : build/m0-baseline/ekoc.exe
size        : 1382568 bytes
sha256      : a8e86b48f3ba6eb8f8e2fa13e385daba83ce2c8bcc520574727740d788e6679f
built       : 2026-09-30 20:51:34 +08:00
built from  : 主工作区 = 186795f + 剥掉 7 处 BOM
```

这个 `a8e86b48f3ba…` 正是早先那两次主工作区运行里
`diff_backends.py` / `ci_check.py` 自己打印的「ekoc 指纹 a8e86b48f3ba」——
即那两次跑的就是这个二进制,和 §2 的时间线对得上。

> **口径提醒**:两个二进制**大小完全相同(1382568)但 sha256 不同**。
> 因为一个来自 `git archive` 归一后的树(BOM/CRLF 已换),另一个来自
> 工作区树。差的是编译输入的字节,不是行为(§1.4 已用 72/73 逐字节证明)。
> 后续任何一次运行,**先记 sha256 再下结论**,否则无法区分
> 「代码变了」和「二进制被人换了」。



### 关于 `ekoc.exe` 不可搬移(本轮踩到,值得记)

native 后端调 g++ 时用的是**相对** include 路径:

```cpp
// interpreter/main.cpp:430
std::string cmd = "g++ -std=c++17 -O2 -Iinterpreter/backends -o \"" ...
```

即 `eko_runtime.h` 靠 **cwd** 解析,不靠 exe 位置。单变量验证
(同一二进制、同一输入,只改 cwd):

```
native from WRONG cwd (build/m0-baseline)      ->  rc=1
native from CORRECT cwd (src-186795f root)     ->  rc=0
  src-186795f : interpreter/backends/eko_runtime.h 存在 = True
  m0-baseline : 存在 = False
```

我第一次跑输出捕获时 cwd 在 `build/m0-baseline`,于是 **73 个用例 native 全挂**,
报 `fatal error: eko_runtime.h: No such file or directory`。这看起来像
「native 代码生成全面崩了」,实际只是工作目录不对。
**任何 harness 只要 cwd 不对,就会得到 100% native 假失败。**
建议后续把 `-I` 改成由 exe 自身位置推导,或至少在 harness 里固定 cwd 并断言。

---

## 7. 纪律自检

| 纪律 | 结果 |
|---|---|
| 禁止修改任何 `.expected` 让测试变绿 | **零 `.expected` 改动**(`git status` 无任何 `.expected`) |
| 禁用 `Set-Content` / `Out-File` / `>` | 全部文件写入用 Edit 工具或 Python 二进制模式 |
| 改完必跑 `check-encoding.ps1` | **已跑,exit 0** |
| 不许 `git commit` / `add` / `reset` / `stash` | **一次都没执行**。只用了只读的 `status` / `diff` / `archive` / `show` |
| 「独立提交,不与 GC 改动混」 | 我的改动就是 7 个文件各删 3 字节,不含任何 GC 逻辑。**但注意 §8 的提交卫生问题** |

---

## 8. 需要调度方处理的两件事

**(a) 提交卫生:我的 7 个文件与别人的 M1 改动混在同一个 `git status` 里。**
`git status` 现在有 12 个 `M`,其中只有下列 7 个是我的:

```
interpreter/runtime/Hook.hpp
interpreter/runtime/Scheduler.hpp
interpreter/runtime/Syscall.hpp
interpreter/runtime/Task.hpp
interpreter/vm/VMOptimized.hpp      <- 注意:此文件已被别人叠加了 M1 内容
test/rt_selftest.cpp
tools/ekofmt/ekofmt.cpp
```

其中 **`VMOptimized.hpp` 既是 M0 的 BOM 文件、又是 M1 改动最重的文件** ——
它无法被干净地拆成两个提交。若要「BOM 独立提交」,这个文件做不到;
建议 BOM 提交里排除它,或接受它与 M1 同提交。这一点需要调度方裁决,
我不自行决定。

**(b) `test_gcmark.eko` 已进工作区但无 `.expected`。**
73 条命令跑的是基线树,不含它。后续里程碑的用例数会从 73 变成 74,
届时「73/73」这个基线数字必须相应改口径,否则会被误读成回归。

---

## 9. 落盘清单(`build/m0-baseline/`)

全部在 `build/m0-baseline/`(`build/` 已被 gitignore,不会污染提交):

```
05-baseline-186795f-meta.txt   基线元信息:时间戳 / commit / 二进制 sha256 / 用例数
06-baseline-run_all.txt        ① run_all_expected.py 完整输出 (73 passed / 0 failed)
07-baseline-outputs.txt        ③ capture_outputs.py 完整输出 (73 例 VM+native 捕获)
08-baseline-diff_backends.txt  ② diff_backends.py 完整输出 (92 例)
09-baseline-ci_check.txt       ④ ci_check.py 完整输出
04-bom-diff-evidence.txt       7 个文件逐个的 git diff 首行证据 (BOM 以 <BOM> 显形)
manifest.json                  每例 rc / sha256 / 字节数 / stderr + 38 个无 golden 用例清单
outputs/vm/<case>.txt          73 个文件,VM stdout 原样 (34975 字节)
outputs/native/<case>.txt      73 个文件,native stdout 原样 (34578 字节)

outputs/ 整树 sha256: adf2e2248c70bca9f35587b4e8b24605e6ad5f41b309f73c2e992cb57b8121b1

脚本(可重跑):
  strip_bom.py       剥 BOM,含「除 BOM 外 sha256 必须不变」的断言
  capture_outputs.py 捕获 73 例输出内容;已内含 os.chdir(源码树根) 修正(见 §6)
```

被丢弃的运行(**不建议当作基线**,保留仅为留痕):

```
01-run_all_expected.txt   主工作区 20:51 的 73/73 —— 有效,但取样时机恰在 M1 改动前,
                          同一份源码在 pinned 树上重跑得到同样 73/73,故结论一致
02-diff_backends.txt      主工作区 20:57 —— 横跨 M1 改动,含 4 例假失败,已作废
03-ci_check.txt           主工作区 20:59 —— 同上,且其自身检出 test/ 中途被改,已作废
```

### 后续里程碑怎么用这份基线

```powershell
# 1) 重跑捕获,与 M0 逐字节比对
$env:EKO_BIN='<新二进制>'; python build\m0-baseline\capture_outputs.py <源码树根>
# 2) 只关心行为差异时,比 manifest 里的 sha256
python -c "import json;a=json.load(open('build/m0-baseline/manifest.json'))['cases'];b=json.load(open('build/m0-baseline/manifest.json'))['cases']"
# 3) 整树内容比对
python -c "import hashlib,os;h=hashlib.sha256();[h.update(open(os.path.join('build/m0-baseline/outputs',d,x),'rb').read()) for d in ('vm','native') for x in sorted(os.listdir('build/m0-baseline/outputs/'+d))];print(h.hexdigest())"
#    -> 应为 adf2e2248c70bca9f35587b4e8b24605e6ad5f41b309f73c2e992cb57b8121b1
```

**每次运行前先记 `sha256` 和 `mtime`**,再引用它的结论 —— 否则无法区分
「代码变了」和「二进制被人换了」(§8 提到共享 `ekoc.exe` 在审计期间被换过)。
**运行前确认 cwd 是源码树根**,否则 native 全挂(§6 末尾)。

### 回退方式

- 我的工作区改动只有 7 个文件各删开头 3 字节。回退:
  `git checkout -- <那 7 个文件>`(注意:`VMOptimized.hpp` 已被别的 session 叠加了
  M1 内容,**不可**这样回退,否则会连带删掉别人的工作;该文件的 BOM 需手工加回)。
- 基线快照 `build/m0-baseline/src-186795f/` 与两个二进制都是只读产物,
  删掉重建即可,不影响仓库。
- `build/` 已 gitignore,无需清理。

