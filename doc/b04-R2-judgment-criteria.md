# R2：判定标准本身（第 2 轮）—— 修复、替换、以及一个 rebuild 带出来的真缺陷

日期：2026-10-02
仓库：`D:\project\litematica-preview\ekolang`
HEAD：`bf38222`（**未提交、未推送**）
被测 exe：本轮重建后 sha256 `26aca819feeeb1d20b794fa9a372f5d99484c01c2e3cac72b89f8431e52cd18b`

---

## 0. 结论

7 项任务里 **6 项已闭环并有反向对照**，1 项（Task 7 上版本控制）已暂存未提交，
**真仓库清单逐字节未变**（`67e717…a90209`，mtime `2026-10-01T06:18:57.4958645Z`）。

rebuild 之后查出一个**真实的协程内容缺陷**：5 个协程并发做运行时字符串分配时，
0.5%–0.75% 的运行会**丢一整行、重复一整行、或打出残行**。
已用两个 exe 做对照证明**它不是 rebuild 引入的**，重建前就存在。

本轮另外两件事被用户明确挡下：候选清单**不落地**（见 §6），8 个误豁免用例**只认证不登记**（见 §5）。

---

## 1. 状态表

| # | 任务 | 状态 | 证据强度 |
|---|---|---|---|
| 1 | `--amend` 静默吞掉其他条目 | **闭环** | 实测通过（5/5 臂，含反向对照） |
| 2 | 替换「跑 30 次」稳定性判据 | **闭环** | 实测通过（4 个对照全过） |
| 3 | 可审计的豁免机制 | **闭环** | 实测通过（12/12 检查） |
| 4 | 登记 5 条基线 | **闭环（仅沙箱）** | 实测通过；真仓库未落地 |
| 5 | amend 4 处哈希不符 | **闭环（仅沙箱）** | 实测通过；真仓库未落地 |
| 6 | 环境缺陷（假 P0 + `0xC0000135`） | **闭环** | 实测通过（8/8） |
| 7 | 未纳管的门禁脚本 | **已暂存未提交** | `git status` 实测 |
| 附 | round-1 Task 2 在重建 exe 上复验 | **闭环** | 实测通过（本轮新增） |
| 附 | 协程并发内容缺陷 | **新发现，未修** | 实测通过（4 臂对照 + 双 exe 对照） |

---

## 2. Task 1 —— `--amend` 静默吞掉其他条目（闭环）

**根因**：`test/verify_expected_manifest.py` 的 `carry_over_entry`（L485）文档写「不改变 sha256」，
实际却调用 `_entry_common`，而 `_entry_common`（L481）把磁盘上的 `sha256` 一起带了出来。
`--update` 有闸 1 挡着，`--amend` 没有。

**复现**：4 处不符 → amend 1 条 → **另外 3 条被静默改写**，不符数 4→0。

**修法**：
1. 拆出 `_entry_descriptive`（只含 bytes/lines），与 `_entry_common` 分离；
2. `cmd_amend` 显式写 `entry["sha256"] = new_sha`；
3. 新增**闸 4**：任何非目标条目的 sha 会变就拒绝执行、exit 2、**零字节落盘**。

**反向对照（关键）**：ARM 2 故意把缺陷重新引入 → 拒绝执行、零字节落盘，
证明闸 4 是承重的，不是摆设。

---

## 3. Task 2 —— 替换「跑 30 次」判据（闭环）

新文件 `test/verify_stability.py`。设计要点：

- 枚举**确定性配置网格**（8 格：gc none/mark-sweep × 默认/`--optimized` × arena 1M/4M）；
- 按**输出模态基数**判稳定，**不**按「等于基线」；
- 源码声明 `// diff: unordered` 时归一化成**行多重集**，否则按原始字节
  （复用门禁自己的 `is_unordered`，不另发明标记名）。

**4 个对照全部按预期**：
| 对照 | 做法 | 预期 | 实测 |
|---|---|---|---|
| A | 抹掉 unordered 标记 | 判成 multimodal / RED | 达成 |
| B | 同一文件保留标记 | stable / GREEN | 达成 |
| C | 确定性程序 | GREEN | 达成 |
| D | 单模态但基线被投毒 | mismatch / RED | 达成 |

全量 N=192：**105 stable，1 multimodal（`test_goroutine`）**。

**检出能力**（残余模态真实概率 p 时漏检 `(1-p)^N`）：
N=30 → 1.7% 概率的模态漏检 59.8%；N=64 → 33.4%；N=192 → 3.7%。

### ⚠️ 适用范围声明

这套判据**只在 ekolang 上验证过**。网格格子的选法（哪 8 格、`--optimized` 读不读
`GcStrategy`、`--max-heap` 为什么默认不进网格）都依赖 ekolang 的具体实现，
**换到别的仓库必须重新验证，不能直接套用**。

两个已知的口径边界，写在这里以免被当成 bug：
- `--gc-arena-size 65536` 会 `0xC0000005` 崩溃，已排除出网格（另记为独立缺陷）；
- `--max-heap` 默认不进网格，因为它会让 3 个 `nogc_oom_*` 报假 `runtime`
  （那 3 个用例的契约就是退出 1，见 `nogc_oom_controlled.eko:39`）。
  需要时用 `--with-heap-pressure` 打开。

---

## 4. Task 3 / 4 / 5 / 6 / 7 —— 摘要

**Task 3（豁免机制）**：`test/.no-baseline-exemptions.json`，26 条逐条豁免，
每条理由唯一、每条带机器可校验的 `evidence`。门禁 `verify_expected_manifest.py`
已接入 `load_exemptions` / `check_exemptions`，**双向**：缺豁免→红，
豁免悬空/过期→红，审计链不全→红。12/12 检查通过。

**Task 4 / 5**：全部在沙箱 `C:\Users\Public\tmp\opencode\ekor2\` 完成。
4 次 amend 每次单独记录清单 sha256 前后值，不符数 4→3→2→1→0，**每次零附带改动**。
沙箱终态：94/111 一致，0 不符，0 不变量违反。17 条未登记基线**保持红**。

**Task 6**：`run_all_expected.py` 加 `EKOGATE_REASON=`（3 处）；
`ci_check.py` 按 reason code 分类 —— `toolchain-missing` 降到 **P2**（附「不要去查 ekoc，它没坏」
和两条绕行方案），产品失败仍 P0，无 code 时 P0-unknown（**不猜**）。
stderr 截断 300→1200（原来正好把唯一那条绕行方案截掉了）。
`--json` 增加 `axis_status`，轴未验证时退出码不再谎报 0。8/8 通过。
`P2` 档位本来就是现成的（`ci_check._report_findings`），没加新管道。

**Task 7**：`git check-ignore -v` 对两个文件都**无输出** —— `.gitignore` 是清白的，
它们只是从来没被 `git add` 过。已 `git add` 93 个文件（门禁脚本、两份清单、
`test/*.eko`、`test/*.expected`、`arena_align_probe.cpp`、`doc/`）。
剩余未跟踪 **1** 个（中文名 txt）。**未提交**。

---

## 5. 追加：8 个误豁免用例的稳定性认证（实测通过）

round-1 的 34 条豁免里，证据显示 8 条站不住。我故意没给它们写豁免，让门禁保持红。

用户裁定：**只做认证，不登记、不豁免**（选项 2），且必须用 Task 2 的新判据。

> 前置确认：新判据**已落地** —— `git ls-files --error-unmatch test/verify_stability.py`
> 有输出，且在 `git diff --cached --name-only` 里。所以跑，不是退回选项 1。

### 需要先补的一个能力

这 8 个都只有 `.eko`、**没有 `.expected`**，而 `discover()` 只收有基线的用例，
且原判据把「无基线」和「多模态」都归成一句 `no-baseline` —— 那样跑出来的数字
回答不了用户问的问题（「是不稳定，还是只是缺 baseline？」）。

改了 `verify_stability.py` 两处（并对全量做了回归，见 §8）：
1. 无基线 + 单模态 = 新判据 `single-mode`，理由串写明「缺基线，不是抖动」；
2. 结果 JSON 增加 `mode_text`，把每种模态的归一化原文落盘 —— 单模态时它就是候选基线
   （脚本**不写** `.expected`）。

### 命令与结果

```
python -X utf8 test\verify_stability.py \
  --case gc_churn --case gc_oom --case test_defer_min --case test_int \
  --case test_int2 --case test_int_str --case test_int_val --case test_range_simple \
  --reps 24 --json C:\Users\Public\tmp\opencode\ekor2\t8_stability.json
exit=2
判据 = 8 格 × 24 次/格 = 192 样本/用例，共 1536 次运行
```

**8/8 全部 `single-mode`：模态=1，raw 形态=1，192/192 样本完全一致。**

| 用例 | 模态 | raw形态 | 样本 | 实测输出（唯一一种） |
|---|---|---|---|---|
| `gc_churn` | 1 | 1 | 192/192 | `[1..10]` + 长 x 串 + `CHURN_OK` |
| `gc_oom` | 1 | 1 | 192/192 | `SHOULD_NOT_REACH` ⚠ 见下 |
| `test_defer_min` | 1 | 1 | 192/192 | `before` / `hello` / `after` |
| `test_int` | 1 | 1 | 192/192 | `123` |
| `test_int2` | 1 | 1 | 192/192 | `123` / `123` |
| `test_int_str` | 1 | 1 | 192/192 | `123` |
| `test_int_val` | 1 | 1 | 192/192 | `123` |
| `test_range_simple` | 1 | 1 | 192/192 | `10` / `20` / `30` |

**回答用户的问题：这 8 个都不抖。它们缺的只是基线。** round-1 给它们的豁免理由站不住。

### `gc_oom` 必须单独说一句

`gc_oom.eko` 打出 `SHOULD_NOT_REACH`，看着像失败，其实是**默认网格里没有堆压力**，
它本来就不该触发。单独测了受压那一侧：

```
python -X utf8 -c "... [EKO,'--gc='+gc,'--no-cache','--max-heap',h,SRC] ..."
gc ∈ {none, mark-sweep} × h ∈ {4194304, 8388608, 16777216} × 4 次 = 24 次
```
- `--max-heap ≤ 16MB`：**rc=1**，24/24，`SHOULD_NOT_REACH` 从未到达，
  stderr 24 次**逐字相同**：`错误 [0:0]: RE_RUNTIME: OutOfMemory: requested 408 bytes but heap limit reached after GC`
- `--max-heap 64MB`：8/8 rc=0，正常到达 `SHOULD_NOT_REACH`

**所以 `gc_oom` 在两个区制下都是确定性的，它的契约是条件性的**，不是「某一份固定 stdout」。
仓库里已有现成先例：`nogc_oom_controlled.eko` **有** `.expected`，
但那份 golden 只覆盖 rc==0 那一支，OOM 那一支写在 `test/run_gc_matrix.py` 的 `OOM_EXPECT`
（`nogc_oom_controlled.eko` 头部自己就是这么写的）。而 `OOM_EXPECT` 里**目前没有 `gc_oom`**。

⇒ 建议（**本轮不做**，登记/写文件都要动清单，超出授权）：
1. 给 `gc_oom` 补 `.expected`，内容 = rc==0 那一支的 `SHOULD_NOT_REACH`；
2. 给 `OOM_EXPECT` 加一条 `gc_oom.eko`，值已实测齐：
   `max_heap: 16777216`、`expect_rc: 1`、
   `oom_stderr: r"RE_RUNTIME: OutOfMemory: requested (\d+) bytes but heap limit reached after GC"`、
   `requested_range: (1, 65536)`（实测恒为 408）。

---

## 6. 候选清单：**已验证待授权，本轮不落地**

用户裁定不落地。理由记录在案：`build_manifest` 把 `MANIFEST_VERSION` 硬编码成 2，
所以覆盖即**隐式完成 schema v1→v2 迁移**；而把「登记 5 条基线」和「迁移 schema」捆在
一次覆盖里，之后无法判断任何异常是哪一件引起的。真仓库保持 `67e717…a90209` 逐字节不动
（本轮结束前后各核一次，均一致）。

留在沙箱：候选清单 `sha256 2a4baac9ba35e79e14e44f6a360519dd565e5c43f8b209338815f8894e9966ca`
（v2，94 条），以及 5 个新 `.expected`（`func_full` 10B、`min2` 5B、`min3` 4B、
`test_go_features` 66B、`test_range2` 13B）。

---

## 7. 追加：rebuild 复验 + 一个真缺陷

### 7.1 rebuild 本身

`build.bat` 第一次直接失败（`g++` 不在 PATH）。把
`C:\Environment\cpp\mingw64\bin` 加进**同一次** PowerShell 调用后成功，`exit=0`。

**注意**：`ekoc.exe` **不是可复现构建**。重建后 sha256 从
`1992E8CC…` 变成 `26ACA819…`，但逐字节 diff 只有 **5 个字节**不同，全在 PE 头里：

| 偏移 | 含义 | 旧 | 新 |
|---|---|---|---|
| `0x88`–`0x8A` | COFF `TimeDateStamp`（4 字节，其中 3 字节取值不同） | `2026-10-01 05:45:17Z` | `2026-10-02 09:18:07Z` |
| `0xD8`–`0xD9` | PE 校验和 | — | — |

长度完全相同（1333206 字节），代码段逐字节相同。
⇒ **任何拿 ekoc.exe 的 sha256 当不变量用的做法都不成立。**
清单门禁只哈希 `.expected`，所以门禁本身不受影响。

`python tools\check_build_freshness.py` → `exit=0`，「新鲜」，48 个源、0 个过期。

### 7.2 round-1 Task 2 在重建 exe 上复验（实测通过）

```
python -X utf8 test\run_all_expected.py --target both --gc both
exit=1
==== 106 cases: 98 passed / 8 failed (both/both) ====
  both-ok 98   vm-only 8   vm-bad 0   both-bad 0
```
8 个失败**全是 native 单侧**（`COMPILE-FAIL` / native backend 不支持的语句/表达式），
属于已知功能缺口，**VM 侧零失败**。三个带 unordered 标记的用例
`nogc_eq_chan` / `test_coroutine_args` / `test_goroutine` 两条 VM lane 全 OK。
跑前跑后 exe sha 一致，本轮结论有效。

反向对照（`--gc=none --no-cache`，N=120/用例）：

| 用例 | raw 字节形态 | 行多重集形态 | 逐行比 | 判据口径 |
|---|---|---|---|---|
| `nogc_eq_chan` | **3** | **1** | RED 3/120 | GREEN 120/120 |
| `test_goroutine` | **19** | **1** | RED **75/120（62.5%）** | GREEN 120/120 |
| `test_coroutine_args` | **2** | **1** | RED 1/120 | GREEN 120/120 |

三例都是「多顺序、单内容」⇒ **`ORDER-ONLY`**：round-1 那次
「先 30/30 全过、下一窗口 22/30 失败」是**判据用逐行字节比**打在一个显式声明
`// diff: unordered` 的文件上，不是产品抖动。
`test_goroutine` 逐行比会红 62.5%，与 round-1 报的 ~73% 同量级，方向一致。

> 诚实标注：`nogc_eq_chan` 逐行比的红率只有 2.5%，**复现不出** 22/30（73%）那个具体数字；
> 能复现同量级的是 `test_goroutine`。所以「判据用错」这个结论成立，
> 但「22/30 这个具体比例」我没能复现，写在这里以免被当成已验证。

### 7.3 真缺陷：`test_goroutine` 会丢行/重复行/打出残行

**怎么发现的**：写反向对照脚本时漏了 `--no-cache`，结果 80 次里 79 次 stdout 为空、
stderr 是「协程调度器没有启用」、**rc 却是 0**。查下去发现是
`doc/b04-d3b-stageB-criteria.md:163-180` 已记录的**字节码缓存缺 scheduler 标志**
缺陷（缓存命中路径 `Interpreter.hpp:573-604` 直接 return，`enableScheduler()` 只在
`Interpreter.hpp:777-780` 的非缓存路径），**门禁永远带 `--no-cache`，所以永远看不见它**。
补上 `--no-cache` 后，才暴露出下面这个**它挡不住**的缺陷。

**是什么**：`test_goroutine.eko`（5 个协程，每个 `print("worker " + id + " done")`）
在 8 格网格里有多种**内容**不同的输出。基线是 A/B/C/D/E 五行齐全。

`--gc=none --no-cache`，N=6000，16 线程：
- rc **6000/6000 都是 0** —— 缺陷**从不体现在退出码上**
- raw 字节形态 **333** 种（正确内容的各种排列）
- 行多重集形态 **23** 种
- 与基线一致 5962/6000（99.367%），**不一致 38/6000（0.633%）**

38 次异常归成**四种签名**：

| 签名 | 次数 | 样子 |
|---|---|---|
| **A. 整行丢失 + 整行重复**（无字节级残缺） | 23 | `A B D E E`（C 没了） |
| **B. 行被截断 + 整行重复** | 8 | `A worker C` + `worker C done` |
| **C. 行中间出现 NUL 字节** | 2 | `worker B\x00done` |
| **D. 真残行**（用例头部预言的那种） | 5 | `worker B done done` |

**签名 C 里的 NUL 字节是最硬的证据** —— 那不是顺序问题，是内存被写坏了。
**签名 A 占 23/38 = 61%，而它是「整行丢 + 整行重」，不是残行** ——
`test_goroutine.eko:7-9` 的头部只预言了残行（`worker Aworker Bdone done`），
**没预料到丢整行**。用例注释低估了失败面。

**判据是什么**：4 个源码变体对照，把「并发」和「运行时分配」两个变量分开
（全部 `--gc=none --no-cache`，N=3000/组，16 线程）：

| 变体 | 并发度 | 运行时堆分配 | 异常率 | raw形态 | 模态数 |
|---|---|---|---|---|---|
| base 5协程+拼接 | 5 线程 | 有 | **0.867%** (26/3000) | 248 | 16 |
| V1 5协程+**字面量** | 5 线程 | **无** | **0.000%** (0/3000) | 239 | **1** |
| V2 **20**协程+拼接 | 20 线程 | 有 | **3.533%** (106/3000) | 2012 | 90 |
| V3 **0**协程+拼接 | 1 线程 | 有 | **0.000%** (0/3000) | 1 | **1** |

判读：
- **V3 = 0** ⇒ print + 拼接本身是确定性的，**并发是必要条件**；
- **V1 = 0** ⇒ 同等并发下去掉运行时分配就没了，**变量是堆分配**；
- **0.867% → 3.533%，并发 ×4 时缺陷率 ×4.07** ⇒ 随并发度线性上升，竞态特征。

⇒ 假设：**堆分配器不是线程安全的**。5 个真 OS 线程（`Scheduler.hpp:73-76`
`workers_.emplace_back`，每个 goroutine 一个 `std::thread`）并发在堆上新建字符串，
撞坏分配器。`printMutex`（`VMOptimized.hpp:1490`）只保护 `std::cout` 那一步，
管不到分配。

**这一条是「只是分析」**：我没有定位到具体哪行分配器代码。
V1/V2/V3 只把变量分离到了「堆分配」，没有再往下走。

### 7.4 「这是不是我 rebuild 引入的？」——不是，有实测

这是必须回答的问题，做了对照。保存了重建前的 exe（`ekoc.pre.exe`），
用**同一份脚本、同一个格子、同一个 N** 只换 exe 跑：

```
python -X utf8 exe_ab.py 6000 16
格子 = --gc=none --no-cache   N=6000/个 exe  jobs=16
```

| exe | 异常 | 率 | raw形态 | 模态数 | rc≠0 |
|---|---|---|---|---|---|
| pre-rebuild `1992e8cc…` | 30/6000 | **0.500%** | 288 | 20 | 0 |
| post-rebuild `26aca819…` | 45/6000 | **0.750%** | 318 | 21 | 0 |

统计检验（两比例 z 检验）：差值 +0.25pp，z=1.737，**双侧 p=0.082**，
差值 95% CI = [−0.03pp, +0.53pp]（含 0）。两个 exe **统计上不可区分**。
再加上 §7.1 的逐字节证据（只差 5 个 PE 头字节）⇒ **缺陷与 rebuild 无关，重建前就存在。**

### 7.5 这个缺陷为什么门禁一直看不见

因为三个门禁 runner **每次都传 `--no-cache`**（`run_all_expected.run_one()` L337），
而 `test_goroutine.eko` 的 golden 差的是**行多重集**——
签名 A（整行丢 + 整行重）在乱序归一化后仍然不等于基线，会被抓到；
但它 0.63% 的发生率，单次门禁跑几乎必然落在那 99.37% 里。
**这不是门禁的 bug，是「用单次运行当确定性判据」的固有漏检**，
也正是 Task 2 那套网格枚举判据存在的理由 —— 它在 N=192 下能抓到。

---

## 8. 我这一轮自己犯的错（都自查出来了）

1. **`exe_ab.py` 第一次跑出 100% 异常**。原因：重建前的 exe 拷在 temp 目录，
   旁边没有 MinGW DLL，6000 次全是 `0xC0000135`。
   我看到「rc非0=6000、raw形态=1、模态数=1」这个三元组就判定「进程根本没起来」，
   而不是「更抖了」，于是补拷 DLL 重跑。**这条差一点变成一个假结论。**
2. **变体对照第一版全错**：`want` 集合里漏了 `main: launched 5 workers`，
   于是 base/V1/V2/V3 **全部**报 100% 异常 —— 连确定性的 V3 也报 100%。
   是靠「V3 明明只有 1 种形态却报 100%」发现的。
3. **第一版反向对照漏了 `--no-cache`**，结果被字节码缓存缺陷污染，
   得出的「test_goroutine 多模态」结论是假的（真实现象是 stdout 全空）。
4. **前一轮遗留**：`v1` 条目去比不存在的 `first_registered_sha256` → 89 个假「链条断裂」；
   `[:-4]` 用在 `.expected` 上（9 字符不是 4）→ 把 C 算成 106 而不是 0；
   控制组 D 的投毒串 `"30"` 是静默空操作；`--quick` 抑制了工具链路径，
   导致 Task 6 第一次验证无效。

---

## 9. 未做的事（明确留给下一轮）

| 项 | 为什么没做 |
|---|---|
| 候选清单落地 + 5 个新 `.expected` | 用户裁定不落地（§6） |
| 8 个用例登记基线 | 用户裁定只认证不登记（§5） |
| `gc_oom` 补 `.expected` + `OOM_EXPECT` 条目 | 要动清单/写文件，超出授权 |
| 协程并发分配缺陷的定位与修复 | 本轮只做到「分离到堆分配」，没往下走（§7.3） |
| 字节码缓存缺 scheduler 标志 | 已知缺陷（`doc/b04-d3b-stageB-criteria.md`），本轮只是重新撞上 |
| `--gc-arena-size 65536` → `0xC0000005` | 已排除出网格，另记为独立缺陷 |
| commit / push | 硬约束 |

---

## 10. 判据的适用范围（复述，因为容易被忽略）

`verify_stability.py` 的网格、模态基数判据、`is_unordered` 归一化口径，
**只在 ekolang 上验证过**。换仓库必须重新验证，尤其：
网格格子的选法依赖 ekolang 的 `--optimized` / `--gc-arena-size` 语义；
`--max-heap` 默认不进网格的理由是 ekolang 特有的 `nogc_oom_*` 契约。