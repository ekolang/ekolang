#!/usr/bin/env python3
# -*- coding: utf-8 -*-
r"""防线 2 —— `.expected` 哈希清单校验（B04 §4.3 / 收口清单 E16）。

════════════════════════════════════════════════════════════════════════
⚠ 先读这一段：**稳定性闸在真仓上不可观测**（结构性事实，不是 bug）
════════════════════════════════════════════════════════════════════════

闸 2（单模态判据）整段 —— 668/格 默认值、漏检概率报告、`--stability-reps`
覆盖代价告警 —— 全部挂在 `cmd_update` 的 `if unverified_new:` 之下
（见「闸 2 = 单模态判据」那段）。**只在 `--update` 下可达。**

而真仓禁止跑 `--update`（会写清单 → 顺带做 schema v1→v2 迁移 →
`carry_over_entry` 回填 `first_registered_sha256`，把 C′「无独立证人」
这个信号擦掉）。于是：

    真仓上能观测到的只有 `--self-test` 的合成结果（构造假结果，不跑用例）。
    任何「668 在真仓生效过」「真仓上看过漏检概率输出」的声明都是**无源的**。
    在副本（`git archive` + `ekoc.exe` + 3 个 MinGW DLL）里才跑得到真闸。

所以 `--stability-reps` / `--stability-cells` / `--stability-jobs`
在不带 `--update` 时**报错退出 2**，而不是静默接受 ——
静默接受等于留一个「看起来能用、实际不动」的旋钮，你会以为自己检验过了。

（该结论的实测方法：真仓上跑 `python test\verify_expected_manifest.py
--stability-reps 200`，200 行输出里「漏检概率 / 现实假设 / 乐观假设 /
低于默认」各出现 0 次，exit 2。）

── 为什么需要这个 ────────────────────────────────────────────────

威胁**已核实**,不是假想（§4.3 表格,本机实测）:

  test/gen_expected.py:22-25   先无条件写 .expected,**之后**才检查 rc
                              ⇒ 程序失败也照样把错误输出固化成基线
  test/mkexpected.py:46       先用 VM 输出覆盖 golden,之后才比 native

也就是说**「顺手跑一下 gen_expected」这一个动作就能把当前错误行为变成规范**,
而且不留任何痕迹:门禁会变绿,报告里通过数还变好看了。

防线 1（gen_expected/mkexpected 默认拒绝覆盖,覆盖必须显式 `--force`）堵死了
「顺手跑」这个入口。本脚本是**第二道**,抓防线 1 漏掉的那一类:
**显式改了 golden,但清单没跟着改**。

它不是靠「禁止改」��而是靠**让改动显眼**:清单进版本控制,89 行哈希任何一行
变了都会出现在 review 的 diff 里 —— 要改 golden 就必须同时改清单,想在 review 里
藏住它就得同时改两个文件,而这两处改动的动机完全不同,不容易顺手一起做。

════════════════════════════════════════════════════════════════════════
【E16 收口】`--update` 洗白通道:从「按磁盘重算」改成「按磁盘重算 + 用第三方源验证」
════════════════════════════════════════════════════════════════════════

── 漏洞的精确形状（`doc/b04-verify-Y4-boundaries.md` §3.3 实测复现）──

原实现里防线 2 的检测能力**完全等于「清单 == 磁盘」这一个等式**。清单是从磁盘
算出来的,所以 `--update` 在定义上就是「让等式成立」。沙箱实验 2 造了一对
`bogus_case.eko`(只 print("hello")) + `bogus_case.expected`
("SEGFAULT AT 0x0\ntotally wrong output"),一次 `--update` 之后校验 exit 0、
门禁全绿。抓得住的是「改了 golden 没改清单」,抓不住的是:

  (a) 「golden 和清单一起改」  ← 威胁模型里要挡的**正是**这件事
  (b) 「golden 内容是错的」    ← 清单不判断内容对错

── 本轮的两道闸 ──────────────────────────────────────────────────

**闸 1:`--update` 不再能改任何已登记条目的哈希（append-only）。**

  这是关键改动。原来 `--update` 是「把磁盘当前状态整体写进清单」,于是
  「改 golden → `--update`」这两步之后,原始哈希在清单里被**覆盖**掉了,
  review 只能看到新哈希,看不出「它刚才被换过」。

  现在:
    · `--update` 只能**新增**登记（磁盘有、清单没有的 .expected）。
    · 已登记且磁盘哈希**不同**的条目 → **拒绝**,列出并退出非 0,
      要求改走 `--amend`。
    · 首次登记时把当时的哈希**永久冻结**在 `first_registered_sha256`,
      之后任何修订都只能**追加**到 `amendments[]`（from / to / at / reason）,
      `sha256` 是「当前值」,`first_registered_sha256` 是「历史值」,两者都在。

  于是「先改 golden 再登记就合法」这条路被切断了:合法修订必须留下
  `{from, to, at, reason}` 四元组,而 `from` 永远指向当初登记的那个哈希。
  原始哈希从此不可销毁 —— 无论 `--update` 跑多少次。

**闸 2:`--amend` 必须能复现,且必须写理由。**

  `--amend` 会用**固定的基线 exe**（`EKO_BIN` 或 `interpreter\ekoc.exe`）
  实跑同名 `.eko`,要求 **两个 GC 后端**（`--gc=none` / `--gc=mark-sweep`）
  的 stdout 都与 `.expected` **逐字节相同**。不一致就拒绝写入、退出非 0。
  理由（`--reason`,≥8 字,不在占位词表里）与时间戳一并落进 `amendments[]`。

  这把「登记一份没有任何程序能产生的基线」变成了不可能 —— 也就是上面 (b)。
  Y4 §3.3 的两条沙箱实验现在都过不去:实验 2（错基线）被闸 2 拦,
  实验 1（孤儿基线）没有同名 `.eko`,闸 2 直接判「无法复现」。

  执行的 exe 的 sha256 一并记进每条登记,`verify` 时会报出「登记时的 exe」
  与「当前 exe」是否一致 —— 基线换了之后,旧登记的可信度就该被重新审视。

── 这两道闸**不能**做什么（写在这里是为了不让下一个人高估它）──

  1. **不能判断「golden 的内容对不对」。** 闸 2 只要求「有程序能产出它」。
     如果程序本身有 bug,而 golden 如实记录了这个 bug 的输出,闸 2 放行 ——
     因为它确实能复现。内容对错仍然只能靠人审 golden 的 diff。
     **这是有意的分工,不是漏洞**:闸 2 挡的是「凭空捏造的基线」,
     不是「如实记录的 bug」。后者是防线 1 + review 的职责。
  2. **挡不住「改 golden + `--amend`」这一对动作。** 它能让这一对动作
     **留下不可销毁的记录**（`from` 指向原哈希、带时间、带理由）,
     但不能禁止它。要禁止需要 CODEOWNERS / 审批流,不在本文件权限内。
  3. **`gen_unit_tests.py:137,142` 仍是无闸写入路径**（本文件无权修改它）。
     本文件能做的是让后果可见:它写的 10 份 `test_unit*.expected`
     **全部已在清单里登记**（实测 10/10）,所以跑它一次若内容有变,
     `verify` 立刻报「哈希不符」P0。但若紧接一次 `--amend`,
     闸 2 不会拦 —— 因为那些 golden 确实能由 `.eko` 复现（实测 10/10）。
     **残留:一个 Python 计算体、与 VM 无因果关系的写入路径。**
     修法在 `gen_unit_tests.py` 侧（加 `--force` + 复用 `gen_expected.py`）。

── 清单 schema（v2）──────────────────────────────────────────────

    files[<name>.expected] = {
      "sha256":                  当前登记的哈希（= 校验对象）
      "bytes" / "lines":         归一后的大小与行数
      "first_registered_sha256": **首次登记时的哈希,永不改变**
      "registered_at":           首次登记时间（ISO8601, 本机时区）
      "amend_count":             len(amendments)
      "amendments": [ {from,to,at,reason}, ... ]   只追加
      "verified_by": { "ekoc_sha256": ..., "gc_modes": [...] }   仅 --amend 写入
    }

  **v1 清单（无这些字段）仍可校验**,但会报一条 P0:schema v1 没有修订历史,
  闸 1 未生效。`--update` 会把**哈希未变**的 v1 条目就地升级成 v2
  （`first_registered_sha256` 取 v1 记的那个值 —— 那是它当初登记的值,不是新采信的）;
  哈希已变的条目不升级,走 `--amend`。

  ⚠️ **上面那句「那是它当初登记的值」是本脚本里一句未经证实的断言。**
  v1 没有修订记录,所以 v1 记的那个 sha256 既可能是「首次登记的值」,
  也可能是「v1 期间某次 `--update` 覆盖后的值」—— v1 的 `--update`
  **本来就有权改已登记条目的哈希**。两者从清单里**无法区分**。

  实测（2026-10-03 查证,已复核）:那 4 条漂移 golden 在 git 里
  **只有一个 blob（d2bdcb5），且等于漂移后的值**;漂移前的值从未进过任何
  提交 ⇒ 漂移前值的唯一存世记录就是 v1 清单本身,**没有独立证人**。
  （原文案建议「逼人去查 git 历史补」—— 实测那是没有的东西,查不到。）

  ⇒ **处置 = C′：回填清单旧值 + 强制机器可读地标注不可验证性。**
  字段 `files[*].first_registered_provenance`：

      "registered-under-v2"     在 v2 下当场登记,**有证人**
      "v1-migrated-unverified"  从 v1 单一来源回填,**没有独立证人**

  填现值是**错的**（会把「golden 被改过」这段历史抹掉）。标注放在独立字段里
  而**不是**塞进 `reason` 字符串 —— 字符串不会被 `check_entry_invariants`
  读到,冒充成结构化事实。

  这 4 条每次被触碰都打印警告（带 from/to）:`--amend`、`--update --only`
  点名它（已被拒绝也算触碰）、以及 verify 命中它(记为 P1)。
  **迁移前** provenance 字段还不存在,故另按 v1 等价事实
  (清单记的 sha256 != 磁盘当前 sha256) 补判一次 —— 否则告警会恰好
  在最该响的时候不响。

── 不变量自检（verify 模式会查）────────────────────────────────────

  对每条 v2 登记:
    · `amend_count == len(amendments)`
    · `amendments[0].from == first_registered_sha256`
    · `amendments[i].to == amendments[i+1].from`（链不断）
    · `amendments[-1].to == sha256`,或 `sha256 == first_registered_sha256` 且
      `amendments == []`
    · 每条 amendment 的 `reason` 非空、`at` 非空

  任何一条不成立 = **有人手工编辑了 JSON 把哈希换掉而没留记录** → P0。
  这是闸 1 的兜底:即使绕过 `--update`/`--amend` 直接改清单,也会被抓。

── 为什么哈希前要做行尾归一（这一步是必需的,不是洁癖）──────────

`.gitattributes` 声明 `*.expected text eol=lf`,而本机 `core.autocrlf=true`。
后果是**同一个文件在不同机器上磁盘字节不一样**:

    git blob（仓库里存的）        LF
    本机工作区 test_arith_coerce  CRLF
    任意 Linux / CI runner       LF

如果直接哈希磁盘原始字节,清单里就有几十个值是**本机专属**的:
换台机器、或者任何 fresh clone / CI runner,立刻全部报假 P0。
假 P0 比没有门禁更糟 —— 它会把人训练成忽略这个脚本。

所以哈希的对象是**归一后的规范形式**(CRLF→LF)。实测依据:
归一后的字节与 `git cat-file blob` 的输出**逐字节相同**,
即本脚本哈希的就是 git blob 本身。清单因此与机器无关、可进版本控制。

（归一是单向的 LF 化,不做反向转换:仓库契约是 LF,归一方向与 `.gitattributes` 一致。）

── 报告哪些是 P0 ────────────────────────────────────────────────

| 情形 | 级别 | 为什么 |
|---|---|---|
| 某 .expected 哈希与清单不符          | **P0** | golden 被改了 —— 这正是要抓的 |
| 磁盘上有 .expected 但清单里没有      | **P0** | 新用例带了 golden 但没登记,清单从此漏盯它 |
| 清单里有、磁盘上已没有              | **P0** | 用例被删/被改名,清单变成僵尸条目 |
| .expected 没有同名 .eko             | **P0** | 没有任何 runner 会比对它,它是**永不生效的基线** |
| 清单文件缺失/损坏/算法不符          | **P0** | 「无法校验」不能当「通过」 |
| **清单 schema 是 v1**               | **P0** | 闸 1 未生效,`--update` 仍能覆盖历史哈希 |
| **v2 条目不变量不成立**             | **P0** | 有人手工改清单绕过 `--amend` |
| 首次登记值无独立证人（C′）           | **P1** | 不影响退出码,但它撑着一整条修订链 |

**问题总数由脚本自己打印,并且连计数规则一起印（2026-10-03 起）。**

  之前这里只打印每一条 finding、**从不打印总数**,于是「P0 有几个」只能靠人
  把 `[P0]` 行数一遍 —— 两条线分别报 38 和 39,**两个都是人拼的**,
  谁都不是工具说的。而 38/39 之差来自「明细展开行算不算一个问题」。
  一个裸数字正是下一次两条线拼出两个数的原料,所以规则也一起印:

    独立问题 = 类别非 `hash-mismatch-detail` 的 finding 条数
    原始行数 = 报告文本里 `[P0]` 标记出现的次数（含明细展开与行内复述）

  「是否独立」写在**产生该 finding 的地方**（`add_finding(..., independent=)`）,
  不是事后用正则猜 —— 一条哈希不符在报告里出现两行是排版需要,不是两个问题。
  实测本轮开工时: 独立 P0 = 35 = schema 1 + 哈希不符 4 + 未登记 17 + 缺基线 13;
  原始行 = 40 = 35 + 明细展开 4 + schema 行内复述 1。两者都对账打印。

  退出码 → 独立问题数:  `0` = 独立 P0 为 0（**无论 P1 有几条**）;
  `2` = 独立 P0 >= 1。P1 不影响退出码。

**`.eko` 有而 `.expected` 没有 → 只报事实,不定 P0。**

这一条是刻意的:本仓库有一批这种用例（`ci_check.py` 的 `no_golden` 口径）,
把它定成 P0 会让本脚本在干净仓库上永远退 2,而那**不是本脚本该管的账** ——
`ci_check.py` 已经用 `no_golden` 占了同一个退出码（2）。
两处都退 2 会让人分不清是哪道防线报的。所以这里只如实报出事实与名单,
门禁的所有权仍在 `ci_check.py`（B4.5 接入）。

清单里的这个名单每次都从目录**扫描**得出,不是写死的数字 ——
实测本轮开工时是 42,几分钟后另一条线加了 `nogc_escape_return_array.eko`
就变成 43。写死的数字第二天就是错的。

── 合法改动流程（不要手改清单）────────────────────────────────────

    1. 改 .expected（或用 gen_expected.py --force / mkexpected.py --force 重新生成）
    2a. **新增**基线（磁盘有、清单无）:
        python test\verify_expected_manifest.py --update
        → 只登记新文件；已登记条目一个字节都不动
        → ⚠️ **不带 --only = 把磁盘上「全部」未登记的 .expected 都登记。**
          本仓库现在有 17 个这样的文件，其中混着审过的和碰都不能碰的。
          一次顺手 --update 会把它们全登记，「还没人审」这个标记就永久消失。
        → 只登记点名的那些（**推荐**）:
            python test\verify_expected_manifest.py --update --only <name> [--only <name>...]
          其余未点名的会**逐条列出来并标注「跳过（未点名）」**，不是静默忽略。
          点名了但文件不在磁盘、或已在清单里 → **报错并退 2**（不猜你想要什么）。
    2b. **修订**已登记基线（清单有、磁盘已改）:
        python test\verify_expected_manifest.py --amend <name> --reason "<为什么这是对的>"
        → 先用基线 exe 实跑复现，复现不了就拒绝写
        → 追加 {from,to,at,reason}，first_registered_sha256 不动
    3. 提交时**必须**同时包含 .expected 和 .expected-manifest.json 的改动

── `--update` 的两道闸（2026-10-02 起闸 2 换了判据）────────────────

  闸 2（**单模态**，主判据）
      复用 `test/verify_stability.py`：枚举确定性配置网格（8 格 = gc 两套 ×
      VM 两套 × arena 三档），每格重复 `--stability-reps` 次，按归一化后的输出
      **内容**分类，要求模态集合基数 == 1。**默认 8 × 668 = 5344 样本/例**
      （2026-10-03 从 8×24 → 8×200 → **8×668**），每次运行都把格数/次数/
      样本数/漏检概率打印出来，不静默用默认值。

      换判据的理由：**「跑通了」不等于「稳定了」。** 旧闸 2 只问「这份基线
      跑不跑得出来」，那是一次尝试 —— 失败率 p 的用例有 (1-p) 的概率被放行。
      （实测更正：`--reproduce-retries` 只在 verify 路径生效，`--update` 的
      旧闸 2 **一次都没重试**，比「3 次重试」还弱。）
      新闸 2 问的是另一个问题：**输出是不是单一的**。

      网格里的格子走的是**结构上不同的代码路径**，所以只在其中一格出现的模态
      是被**确定性**抓到的，与 p 无关；每格重复只抓同一格内的时序抖动。

      漏检概率**两个假设都印，完全相关的印在前**（2026-10-03 用户裁定 2）。
      它是本项目的**现实假设**：8 个 case 共用同一个编译器、同一台机器、同一个
      进程启动路径，抖动机制很可能是**系统性相关**而不是独立的。
      只印独立那一列 = 挑对自己有利的假设印出来 = 又一个 38/39。

      以实测 p = 11/1600 = 0.006875（`test_goroutine`）定标：

          每格次数  总样本   完全相关(现实,先印)  独立(乐观,后印)
              24      192          0.848              0.266
             200     1600          0.252              0.000016
             400     3200          0.062              ~0
        ->   668     5344          0.010              ~0     <- 默认

      为什么不用 200：它在现实假设下仍有 **25.2%** —— **四次里有一次**把正确
      代码判红。一个四分之一概率误红的闸不是闸；本项目全部工作的目的就是消灭
      假绿，**不能在最后一环引入假红**。668 是现实假设下 ≤1% 的最省档。
      改默认值会被 `--self-test` 的 2e 段拦住（那里断言默认必须是 668）。

      实测耗时（并发 12，单用例 wall clock）：真仓库 24/格 3.4 秒、200/格
      14.1 秒、400/格 29.2 秒、668/格 **50.4 秒**；git archive 副本里
      668/格 **23.4 秒** —— **同一档差 2 倍**，所以别拿估算当实测。
      17 项全登记串行 ≈ 13.4 分钟（668 档）。

      覆盖 `--stability-reps` 时**必须**印一行把代价说清楚
      （「本次 reps=N，低于默认 668，完全相关漏检概率 = X」+ 怎么改回来）——
      只印「默认是多少」不够：有人为了快传个小值，然后忘了自己已经放弃了
      误判率保证。

      ⚠ **单模态（没抓到）时，观测到的次模态比例是 0，但那不等于 p=0。**
      「跑通了」不等于「稳定了」。此时按 **rule of three** 给 95% 上界
      p < 3/N，不印一个假的 0。
      ⚠ 且此时印出的数是**下界**：`miss = (1-p)^N` 关于 p 单调**递减**，
      拿 p 的**上界**代进去得到的是**最小**可能的漏检概率。所以输出写明
      「真实漏检概率只会更高，不会更低」。不标方向的话，0.69 会和上面
      「668/格 = 1.0%」看起来矛盾（其实不矛盾：那个成立于定标 p=0.006875，
      而单模态观测只能给出 p<0.00056 这种小得多的上界）。

  闸 3（**能跑通**，保留为必要条件，不再是充分条件）
      `reproduce_expected`：两个 GC 后端逐字节复现。

  两道都过才登记。刻意**没有**提供 `--skip-stability` 之类后门 ——
  能绕开这道闸的开关本身就是当初那个缺陷。

── 判据自检（`--self-test`）────────────────────────────────────────

  独立子命令，**刻意不在 `--update` 路径上**：它与真实闸 2 同量级代价，
  挂在每次登记上会让成本翻倍；它本来就该在**改判据之后**手动跑一次。
  验三件事，且用**构造的 run_case 形状的假结果**（不跑进程），所以结论
  与机器负载无关：
    1. 判定函数**既会通过也会拒绝**，不是恒返回通过；
    2. 漏检概率算式 (1-p)^N 在两个假设下都对，且「要 <=1% 需多少次」
       在两个假设下**给出不同的数**（差一个格数倍）；
    3. P0 计数口径自洽：明细展开不计入独立总数、findings 与 meta 等长。
  自检通过**不等于**判据在真实用例上够强 —— 它只保证「判据没被改成
  一个恒返回的东西」。真实检出能力由 `--update` 闸 2 逐例打印的
  漏检概率给出。

第 2 步只写清单文件,**永远不碰任何 .expected**。

`--update` / `--amend` 都支持 `--dry-run`:只打印将要发生什么,不写盘。

**审查 `--amend` 记录时请看 `reason` 与 `first_registered_sha256`** ——
一条没有理由、或理由是「修好了」之类占位词的 amendment,本身就是信号。

── 用法 ──────────────────────────────────────────────────────────

    python test\verify_expected_manifest.py                          # 校验（默认）
    python test\verify_expected_manifest.py --update [--dry-run]     # 只登记新文件
    python test\verify_expected_manifest.py --update --only <name>... # 只登记点名的
    python test\verify_expected_manifest.py --amend <name> --reason "<理由>"
    python test\verify_expected_manifest.py --json                  # 机器可读结果
    python test\verify_expected_manifest.py --out <路径>

退出码（与 ci_check.py:856-858 的「框架层问题」同档）:
    0  清单与磁盘完全一致
    2  有 P0（哈希不符 / 未登记 / 僵尸条目 / 孤儿基线 / 清单不可用
              / schema v1 / v2 不变量被破坏）
    2  `--amend` 复现失败 / `--update` 遇到已登记条目哈希不同（都是「拒绝写入」）
    2  `--update --only` 点名了不存在或已登记的目标
    2  `--update` 没有任何新增项同时过闸 2(单模态)与闸 3(能跑通)


── 纪律 ──────────────────────────────────────────────────────────

本脚本**只读** `test\*.expected`,不写、不改、不删任何一个。
唯一的写出口是 `--update` / `--amend` 下的清单 JSON 自身。
不改 `test\run_all_expected.py`、不改 `tools\ci_check.py`（B4.5 才接入,需独占窗口）。
"""
import argparse
import datetime
import hashlib
import json
import math
import os
import re
import subprocess
import sys

# 控制台是 GBK,而摘要里有中文和记号,直接 print 可能抛 UnicodeEncodeError
# 把整轮结果丢掉。照抄 ci_check.py:98-102 的做法。
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except AttributeError:
    pass

HERE = os.path.dirname(os.path.abspath(__file__))          # .../ekolang/test
ROOT = os.path.dirname(HERE)
TESTDIR = HERE

# 单模态判据**复用** test/verify_stability.py,不另写一套。
# 同一个程序在两个门禁里一个顺序敏感一个顺序不敏感、而分歧无处可查,
# 那才是真正危险的 —— 所以归一化口径必须共用同一份代码。
if HERE not in sys.path:
    sys.path.insert(0, HERE)
import verify_stability as _vs          # noqa: E402  (必须在 sys.path 调整之后)
MANIFEST = os.path.join(HERE, ".expected-manifest.json")

ALGORITHM = "sha256"
NORMALIZATION = "crlf->lf"

MANIFEST_VERSION = 2          # v2 = 带 first_registered_sha256 / amendments（闸 1）
SCHEMA_WITHOUT_HISTORY = 1   # v1 = 只有 sha256/bytes/lines，`--update` 能覆盖历史

# 与 run_all_expected.py:127 / gen_expected.py:26 同一取值口径。
EKO = os.environ.get("EKO_BIN") or os.path.join(ROOT, "interpreter", "ekoc.exe")

# 复现闸的取值,同样抄 run_all_expected.py:451（默认两个后端都跑）。
REPRO_GC_MODES = ("none", "mark-sweep")
REPRO_TIMEOUT = 120

# 「输出顺序无关」的标记。**与 run_all_expected.py:213 的 UNORDERED_MARKERS
# 逐字相同** —— 不另发明一套标记名,否则同一个程序在两个门禁里一个顺序敏感
# 一个顺序不敏感,而分歧没有任何地方能看出来。
UNORDERED_MARKERS = ("diff: unordered", "输出顺序无关")


def is_unordered(eko_path):
    """同名同实现于 run_all_expected.py:216,不重新定义判据。"""
    try:
        src = open(eko_path, encoding="utf-8", errors="replace").read()
    except OSError:
        return False
    return any(m in src for m in UNORDERED_MARKERS)

# `--amend --reason` 的最低要求。8 个字是「至少是一句话,不是一个符号」。
MIN_REASON_CHARS = 8
# 占位词:这些「理由」不含任何信息,写了等于没写。
PLACEHOLDER_REASONS = {
    "", "-", "--", "n/a", "na", "none", "null", "nil", "ok", "okay",
    "fix", "fixed", "update", "updated", "regen", "regenerated",
    "test", "testing", "tmp", "temp", "debug", "wip", "tbd", "todo",
    "修好了", "修正", "更新", "重新生成", "测试", "临时", "不知道",
}

# 与 ci_check.py:148-162 的 discover() 同一口径：非递归地扫 test/ 顶层。
# 子目录（如 test/lib/）里的 .expected 不在本清单范围内 —— 与门禁口径一致,
# 否则清单会比门禁多盯一些文件,报出「有 .expected 未登记」这种假 P0。
RECURSE = False

SEP = "=" * 78
RULE = "-" * 78


def now_iso():
    """本机时区的 ISO8601 秒级时间戳。清单里的时间全用它。"""
    return datetime.datetime.now().astimezone().replace(microsecond=0).isoformat()


def disp_rel(path):
    """尽量显示成相对 ROOT 的短路径；跨盘符（$env:EKO_BIN 指到别的盘）时退回绝对路径。

    os.path.relpath 跨盘符会抛 ValueError,那会让 `--update`/`--amend` 变成
    抛栈崩掉而不是干净地拒绝 —— 一个拒绝机制自己崩掉,等于没有。
    """
    try:
        return os.path.relpath(path, ROOT)
    except ValueError:
        return path


def sha256_normalized(path):
    """返回 (归一后 sha256, 归一后字节数, 原磁盘字节数, 归一后换行符个数)。

    归一 = CRLF→LF。理由见模块文档「为什么哈希前要做行尾归一」。
    原磁盘字节数一并返回,只为在报告里说明「这个文件在工作区是 CRLF 但清单按 LF 算」,
    避免有人对着哈希值反复怀疑是脚本算错了。
    """
    with open(path, "rb") as f:
        raw = f.read()
    norm = raw.replace(b"\r\n", b"\n").replace(b"\r", b"\n")
    return hashlib.sha256(norm).hexdigest(), len(norm), len(raw), norm.count(b"\n")


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def discover():
    """复刻 ci_check.py:148-162 的 discover(),返回 (all_eko, gated, no_golden, orphan)。"""
    all_eko = sorted(f for f in os.listdir(TESTDIR) if f.endswith(".eko"))
    exp_names = set(f for f in os.listdir(TESTDIR) if f.endswith(".expected"))
    gated, no_golden = [], []
    for f in all_eko:
        (gated if f[:-4] + ".expected" in exp_names else no_golden).append(f)
    orphan = sorted(exp_names - set(f[:-4] + ".expected" for f in all_eko))
    return all_eko, gated, no_golden, orphan


def scan_expected():
    """返回 {文件名: (sha256, norm_bytes, raw_bytes, lines)}。"""
    out = {}
    for name in sorted(os.listdir(TESTDIR)):
        if not name.endswith(".expected"):
            continue
        out[name] = sha256_normalized(os.path.join(TESTDIR, name))
    return out


# ═════════════════════════════════════════════════════════════════════
# 无基线豁免。**缺了它, 合法无基线会永久掩盖真正的新孤儿。**
# ═════════════════════════════════════════════════════════════════════
#
# 问题的形状（实测, 2026-10-02）：
#   test/ 下有 39 个 .eko 没有 .expected。门禁只能报「39 个没有基线」,
#   而这句话对**每一个**新加的没基线用例都一模一样。于是 34 条早就该有
#   结论的用例 + 1 条今天新加的漏网用例, 门禁给出的信号**完全相同** ——
#   新孤儿就这样被淹在里面, 而且是永久的。
#
# 缺的不是检测（检测早就有了），是**豁免**。
#
# 所以这里不「让它们别报了」，而是把「本来就该没有基线」写成一份
# **带理由、带证据、带批准人、带日期**的表，并且让它双向可查：
#   · 少了豁免  -> 门禁红（有 .eko 无 .expected 且无豁免）
#   · 多了豁免  -> 门禁红（豁免指向已有基线 / 不存在的用例 = 该清理了）
#   · 豁免残缺  -> 门禁红（缺 reason / evidence / approved_by / approved_at）
EXEMPTIONS = os.path.join(HERE, ".no-baseline-exemptions.json")
EXEMPT_REQUIRED = ("reason", "evidence", "approved_by", "approved_at")


def load_exemptions():
    """返回 (exmap, problems)。exmap = {case: 记录}；problems = 错误说明列表。

    文件不存在**不算错** —— 没有豁免表时全部 no_golden 都算未豁免，
    门禁照样红。那是「一条都没批过」的诚实状态，不是崩溃。
    """
    problems = []
    if not os.path.exists(EXEMPTIONS):
        return {}, problems
    try:
        with open(EXEMPTIONS, "r", encoding="utf-8") as f:
            man = json.load(f)
    except (OSError, ValueError) as e:
        return {}, ["豁免表读不出来: %s（无法校验 ≠ 通过）" % e]

    exmap = {}
    for i, a in enumerate(man.get("exemptions", [])):
        if not isinstance(a, dict):
            problems.append("豁免[%d] 不是对象" % i)
            continue
        case = (a.get("case") or "").strip()
        if not case:
            problems.append("豁免[%d] 没有 case" % i)
            continue
        if not case.endswith(".eko"):
            problems.append("豁免[%d] case=%r 不以 .eko 结尾" % (i, case))
            continue
        if case in exmap:
            problems.append("豁免表里 %s 出现两次 —— 一条用例只能有一个理由，"
                            "两条理由必有一条是过期的" % case)
            continue
        missing = [k for k in EXEMPT_REQUIRED
                   if not str(a.get(k) or "").strip()]
        if missing:
            problems.append("豁免 %s 缺 %s —— 豁免必须可审计：谁批的、为什么、"
                            "什么时候、以及凭什么（evidence）" % (case, "、".join(missing)))
            continue
        if (a.get("reason") or "").strip().lower() in PLACEHOLDER_REASONS:
            problems.append("豁免 %s 的 reason 是占位词 —— 写了等于没写" % case)
            continue
        exmap[case] = a
    return exmap, problems


def check_exemptions(no_golden, disk):
    """核对豁免表与磁盘现状。返回 (未豁免, 失效豁免, 说明行)。

    双向都查，是这个机制能不能被信任的关键：
      只查「少了」的话，一张早就过期的豁免表可以永远躺着，
      而它正在给一条**新加的**用例提供非法豁免。
    """
    exmap, problems = load_exemptions()
    lines = ["豁免表:                %s（%d 条）"
             % (disp_rel(EXEMPTIONS), len(exmap))]

    unexempted = sorted(set(no_golden) - set(exmap))
    # 失效：指向不存在的 .eko，或指向已经有基线的用例
    dead = sorted(c for c in exmap if c not in no_golden)
    for c in dead:
        if c[:-4] + ".expected" in disk:
            why = "它已经有 .expected 了 —— 豁免该删掉，基线该进清单"
        else:
            why = "磁盘上已经没有这个 .eko —— 僵尸豁免"
        problems.append("豁免 %s 已失效：%s" % (c, why))
    for c in unexempted:
        lines.append("  ! %-30s 有 .eko 无 .expected 且**无豁免**" % c)
    return unexempted, dead, problems, lines


# mtime 比较的容差。同一秒内写盘的两个文件，st_mtime 可能差几十微秒
# （NTFS / ext4 的时间戳精度），那不叫「.expected 过期」。
MTIME_TOLERANCE_S = 1.0


def scan_stale():
    """返回 [(.expected 名, 落后秒数)]，按落后从多到少排。

    只看「有同名 .eko」的配对 —— 没有 .eko 的孤儿基线是另一个问题（下面那段）。

    **这个结果的权重必须配着读**：mtime 是**工作副本局部**的。
      · git 不保存 mtime。全新 clone 里所有文件都接近 checkout 时刻，
        本函数会返回空列表 —— 而基线照样可能是不对的。
      · 一次批量拷贝 / 批量 touch 会让整片文件同时「变旧」，
        造成成片假阳性。本仓库实测 `test_defer.expected` 落后 652 分钟，
        它的 `.eko` mtime 是 09-29 10:43 —— 与一整批文件同一时刻，
        是批量操作的痕迹，不是「有人改了这个用例」。
    所以它只用来决定「先看哪几个」，真正的判据是 `--reproduce-all`。
    """
    out = []
    for name in sorted(os.listdir(TESTDIR)):
        if not name.endswith(".expected"):
            continue
        eko = os.path.join(TESTDIR, name[:-len(".expected")] + ".eko")
        exp = os.path.join(TESTDIR, name)
        if not os.path.exists(eko):
            continue
        lag = os.path.getmtime(eko) - os.path.getmtime(exp)
        if lag > MTIME_TOLERANCE_S:
            out.append((name, lag))
    out.sort(key=lambda t: -t[1])
    return out


# ═════════════════════════════════════════════════════════════════════
# 闸 2：复现。`--update`(仅新增)与 `--amend` 都要过这一关。
# ═════════════════════════════════════════════════════════════════════

def reproduce_verdict(name, eko_bin=None):
    """跑一遍并给出**带归因**的判定。

    返回 (ok, detail, kind)：

      ok       两个 GC 模式都逐字节复现
      order    输出的**行集合**与基线完全一样，只是顺序不同
      content  行集合就不同（真的内容失配）
      runtime  程序自己失败 / 超时 / 跑不起来
      orphan   没有同名 .eko

    为什么要多一个 `order`（2026-10-02 实测踩到）：
    ----------------------------------------------------
    全量复现第一次给 88/89（`test_goroutine` 挂），十几分钟后**同一 exe、
    同一 .eko**（mtime 09-29 20:21、sha256 都没变）再跑给 89/89。
    所以差异**不可能**来自文件被改，只可能来自同一输入两次跑出不同字节。
    单独测率：30 轮 × 2 模式 → `--gc=none` 19/30、`--gc=mark-sweep` 18/30。
    差异内容是 **goroutine 完成顺序**（worker A..E 的打印次序）。

    原来的实现把这种失配一律报成「基线复现失败」。后果很具体：
    **这条 P0 会随机红。** 一个随机红的门禁比没有门禁更糟 —— 人没法把
    「这次红」和自己的改动对应起来，于是要么学会忽略它（连带忽略真的
    坏基线），要么每次都去查错方向。

    判「顺序」而不是「重试到过就算」的理由：重试仍然是抛硬币。
    按上面量到的率，单个 case 一次跑「两个模式都过」的概率约 0.38；
    只重试 1 次的话，被误判成「确定性失配」的概率还有 0.62² ≈ **39%**。
    而「行集合相同、顺序不同」是**确定性可判**的：同一次比较就能定性，
    不依赖运气，也不依赖重试次数。
    """
    eko_bin = eko_bin or EKO
    if not os.path.exists(eko_bin):
        return False, ("基线 exe 不存在: %s（设 $env:EKO_BIN 指向可用副本）"
                       % eko_bin), "runtime"

    base = name[:-len(".expected")]
    src = os.path.join(TESTDIR, base + ".eko")
    if not os.path.exists(src):
        return False, ("没有同名 .eko（%s），无法复现 —— 它本身就是孤儿基线，"
                       "任何 runner 都不会比对它" % (base + ".eko")), "orphan"

    with open(os.path.join(TESTDIR, name), "rb") as f:
        exp = f.read().replace(b"\r\n", b"\n").replace(b"\r", b"\n")
    exp_lines = exp.splitlines()
    unordered = is_unordered(src)

    done = []
    for gc in REPRO_GC_MODES:
        args = [eko_bin, "--gc=" + gc, "--no-cache", os.path.abspath(src)]
        try:
            # cwd=ROOT 是硬约束,不是习惯:Lexer::config() 用相对路径探 keywords.json
            # （见 run_all_expected.py 的 §cwd 是硬约束）。cwd 不在 ekolang/ 里就探不到,
            # 于是 `+=` 等操作符不被识别,报出一句与根因无关的「全角标点」错误。
            r = subprocess.run(args, capture_output=True, timeout=REPRO_TIMEOUT, cwd=ROOT)
        except subprocess.TimeoutExpired:
            return False, ("%s: --gc=%s 跑 %ds 未退出"
                           % (base, gc, REPRO_TIMEOUT)), "runtime"
        except OSError as e:
            return False, "无法执行 %s: %s" % (eko_bin, e), "runtime"
        if r.returncode != 0:
            return False, ("%s: --gc=%s rc=%d —— 程序自己失败，"
                           "它的输出不能当基线" % (base, gc, r.returncode)), "runtime"
        out = r.stdout.replace(b"\r\n", b"\n").replace(b"\r", b"\n")
        if out != exp:
            out_lines = out.splitlines()
            # 源码自己声明了「输出顺序无关」时,按行集合判定 —— 与
            # run_all_expected.py:361 compare() 同一口径。
            #
            # 为什么必须在这里也认这个标记（实测,2026-10-02）：
            #   test_goroutine / test_coroutine_args 的源码第 1 行就写着
            #   `// diff: unordered`,而 run_all_expected 对它们是**顺序无关**的,
            #   于是那个门禁从来不会因为交错而红。
            #   但本函数逐字节比,所以同一份程序在这里是掷硬币：
            #   实测 180 次里只有 157 次逐字节相同,而**行集合 180/180 全同**。
            #   换句话说,这里报出来的「基线复现失败」不是坏了,是并发程序的
            #   一次合法交错 —— 而一个随机红的门禁比没有门禁更糟。
            if unordered and sorted(out_lines) == sorted(exp_lines):
                done.append(gc)
                continue
            if sorted(out_lines) == sorted(exp_lines):
                return False, ("%s: --gc=%s 行集合与基线**完全相同**、只是顺序不同"
                               "（实际 %d 字节 / 基线 %d 字节）。源码**没有**声明"
                               "「输出顺序无关」,所以这是需要人判断的顺序敏感基线"
                               % (base, gc, len(out), len(exp))), "order"
            got = out.decode("utf-8", "replace").splitlines()[:2]
            return False, ("%s: --gc=%s 实际输出与 .expected 不一致"
                           "（实际 %d 字节 / 基线 %d 字节，行数 %d vs %d）实际开头: %s"
                           % (base, gc, len(out), len(exp), len(out_lines),
                              len(exp_lines),
                              " | ".join(got)[:120] or "(空)")), "content"
        done.append(gc)

    return True, "两个后端均逐字节复现（%s）" % ", ".join("--gc=" + g for g in done), "ok"


def reproduce_expected(name, eko_bin=None, say=None):
    """用固定基线 exe 实跑同名 .eko,看 stdout 是否逐字节等于 .expected。

    返回 (ok: bool, detail: str)。两个 GC 后端都必须复现。

    为什么不校验「内容对不对」:见模块文档「这两道闸不能做什么」第 1 条。
    本函数只回答「有没有程序能产出这份基线」。

    要拿到带归因的 kind（order / content / runtime / orphan）用
    `reproduce_verdict`。
    """
    ok, detail, _kind = reproduce_verdict(name, eko_bin)
    return ok, detail


# ═════════════════════════════════════════════════════════════════════
# 清单构建 / 读写
# ═════════════════════════════════════════════════════════════════════

def _entry_common(disk_row):
    """一条**新增登记**的公共字段,含 sha256。

    **只许真正的新增登记用这个**（磁盘有、清单无 —— 那种情况采信磁盘是对的）。
    已登记条目走 `carry_over_entry()`,那里 sha256 必须原样保留。
    2026-10-02 实测踩过：这里和 carry_over_entry 共用一个字段集,
    结果 `--amend` 一次就静默吞掉了另外 3 条不符项。
    """
    return {"sha256": disk_row[0], "bytes": disk_row[1], "lines": disk_row[3]}


def _entry_descriptive(disk_row):
    """纯描述信息：字节数 / 行数。

    这两个字段与「内容对不对」无关,刷新它们不构成「改基线」,
    所以**已登记条目**可以安全刷新。sha256 不在此列 —— 它就是基线本身。
    """
    return {"bytes": disk_row[1], "lines": disk_row[3]}


# ── C′（2026-10-03）：v1→v2 迁移写入的 provenance 是**不可验证**的 ──
#
# 实测前提（2026-10-03 查证并复核）：那 4 条漂移 golden 在 git 里
# **只有一个 blob（d2bdcb5），且等于漂移后的值**。漂移前的值从未进过任何提交。
# ⇒ 漂移前值的唯一存世记录就是 v1 清单本身，**没有独立证人**。
#
# 所以 v1→v2 迁移会把一个「无法验证的值」写进 `first_registered_sha256`，
# 而 `amendments[0].from` 又以它为起点 —— 整条修订链建在一个未经证实的值上。
# 这不是注释能解决的：注释不会被人 grep，而 `check_entry_invariants` 会拿它
# 当既定事实去校验。所以这件事必须**机器可读**。
#
# 字段设计（表达得下，且不污染 `reason` 字符串）：
#   "registered-under-v2"    在 v2 下当场登记，**有证人**（我们自己看着它写下）
#   "v1-migrated-unverified" 从 v1 清单单一来源回填，**没有独立证人**
#
# 读法：字段缺失 = 未知（老工具写的），此时**不**警告 ——
# 只有「first_registered != sha256」这种**真的有主张需要支撑**的情形才该喊。
# 换句话说：喊的是「这个值撑着一个和现状不同的说法」，不是「这个值没有出处」。
PROV_WITNESSED = "registered-under-v2"
PROV_MIGRATED = "v1-migrated-unverified"


def provenance_warning(name, entry, disk_now=None):
    """该条目是否带着「不可验证的 provenance」？返回警告行列表（空 = 无需警告）。

    判据 = `provenance == v1-migrated-unverified` **且**下面至少一条成立：

      (a) `first_registered_sha256 != sha256`
          —— 已经改过，那么整条修订链以一个没人证过的值为起点。
      (b) `sha256 != 当前磁盘 sha256`（需要传入 `disk_now`）
          —— **还没改、但清单与磁盘已经不一致**。此时一旦 `--amend`，
             被记进 `amendments[0].from` 的就是那个**未经证实的**清单旧值。
          实测（2026-10-03）：不判 (b) 时，连续 `--amend` 那 4 条漂移 golden，
          **只有第一条会告警** —— 因为第一次 amend 会顺带把整份清单迁到 v2，
          于是剩下 3 条变成「已迁移但 first == sha256（两者都还是旧值）」，
          被「没有主张要支撑」的分支判成静默。而它们**马上就要被改**，
          改的时候 `from` 取的正是那个没人证过的旧值。

    ⚠️ **这条警告在迁移之前不会响 —— 而且那恰恰是最该响的时候。**
    本函数判据的第一行是「entry 里有 `first_registered_provenance` 字段吗」，
    而那个字段**要等 v1→v2 迁移（`carry_over_entry`）才写进去**。于是形成
    一个时序闭环：

        迁移前  →  无字段 → 本函数返回空 → 不告警 →  人以为没事
        迁移后  →  有字段 → 本函数才响  → 但此时已经迁移完了

    也就是说：**如果只有本函数，v1→v2 迁移这个动作本身会在完全静默的情况下
    给 89 条条目写下 `v1-migrated-unverified`，而没有任何一处提醒过任何人。**
    这不是「边角情况」，这是它**唯一**会响的时刻就在事后。

    所以调用方**必须**配一个 v1 等价判据补上迁移前那一段 ——
    见 `_provenance_warning_v1_view`：v1 条目 + 无 provenance 字段 +
    「清单记的 sha256 != 当前磁盘 sha256」。实测三条调用点（`--amend`、
    `--update --only` 点名被拒、verify 命中）都已接上补判。

    要改这条判据时记得连带看那三个调用点，否则会把这个时序缝重新打开。

    ─────────────────────────────────────────────────────────────────
    ⚠️ **告警条件必须基于「值是否相同」，不能基于「字段是否存在」。**
    ─────────────────────────────────────────────────────────────────
    字段存在与否**会被迁移本身改变**，所以拿它当判据 = 判据会被自己要防的
    那个动作关掉。

    实测（2026-10-03）：连续 `--amend` 那 4 条漂移 golden，最初只有
    **第 1 条**告警。根因正是这条：

        第一次 amend 会顺带把整份清单迁到 v2，于是剩下 3 条变成
        「已迁移（有 provenance 字段），但 first_registered == sha256
         —— 两者都还是旧哈希」。
        旧判据 `if frs == cur: return []`（= 没有主张要支撑 → 静默）
        把它们判成不需要告警。

    **而它们马上就要被改，改的时候 `amendments[0].from` 取的恰恰就是那个
    没有证人的旧哈希。** 也就是说：旧判据在「即将产生一条以未证实值为起点
    的修订链」这个**最需要喊**的时刻，判定为「静默」。

    修法是加上面第 (b) 条判据（`sha256 != 当前磁盘 sha256` 也要告警）。
    修后副本实测 4/4 都告警。

    推论（会复发）：**判据要锚在「值的关系」上，不要锚在「schema/字段的
    存在性」上** —— 后者会被迁移、升级、默认值填充这些动作重写，
    而这些动作往往正是我们要观察的那一刻。
    """
    if not isinstance(entry, dict):
        return []
    if entry.get("first_registered_provenance") != PROV_MIGRATED:
        return []
    frs = entry.get("first_registered_sha256")
    cur = entry.get("sha256")
    row = (disk_now or {}).get(name)
    now = row[0] if row else None      # disk[name] = (sha256, nb, rb, lines)
    amended = (frs != cur)
    drifting = bool(now) and (cur != now)
    if not (amended or drifting):
        # 既没改过、清单与磁盘也一致 —— 没有任何主张需要支撑，静默。
        return []
    ams = entry.get("amendments") or []
    head = [
        "⚠ %s 的首次登记值**不可验证**（provenance = %s）" % (name, PROV_MIGRATED),
    ]
    if amended:
        head.append("    from (first_registered_sha256) = %s" % (frs or "(无)"))
        head.append("    to   (当前 sha256)             = %s" % (cur or "(无)"))
    else:
        # (b)：还没改，所以 from 此刻还等于 cur —— 但它马上会被记成 from。
        head.append("    from 即将被记成 amendments[0].from = %s"
                    "（= 当前清单记录的 sha256）" % (cur or "(无)"))
        head.append("    to   (当前磁盘 sha256)          = %s" % (now or "(无)"))
    head.append("    这两个值都来自 v1 清单的**单一来源**：git 里该文件只有一个 "
                "blob，且等于漂移后的值；漂移前的值从未进过任何提交 "
                "—— 没有独立证人。")
    head.append("    修订链 amendments[0].from 以这个未经证实的 from 为起点，"
                "所以**不要**把 v2 迁移当成「历史已补全」。"
                + ("（当前已有 %d 条修订记录）" % len(ams) if ams else ""))
    return head


def _provenance_warning_v1_view(name, entry, disk_now):
    """**未迁移**的 v1 条目的等价告警（迁移前也必须能喊）。

    `provenance_warning` 依赖 `first_registered_provenance` 字段，而那字段要等
    迁移（v1→v2）才写进去。于是有个尴尬的时序：**恰恰在迁移发生之前** ——
    也就是最该告警的时候 —— 字段还不存在。

    所以按 v1 的等价事实补判：v1 条目（没有 provenance、也没有
    first_registered 字段）+「清单记录的 sha256 != 当前磁盘 sha256」。
    后者正是那 4 条漂移 golden 的特征。

    与 `provenance_warning` 同形状：未命中返回空列表。
    """
    if not isinstance(entry, dict) or not entry:
        return []
    if entry.get("first_registered_provenance"):
        return []                      # 已有 provenance 字段，交给上面那个判
    if "first_registered_sha256" in entry:
        return []                      # 已是 v2 条目，只是字段缺失（老工具写的）
    cur = entry.get("sha256")
    row = (disk_now or {}).get(name)
    now = row[0] if row else None      # disk[name] = (sha256, nb, rb, lines)
    if not now or not cur or cur == now:
        return []
    return [
        "⚠ %s 的首次登记值**不可验证**（尚未迁移，provenance 字段还不存在，"
        "按 v1 等价事实告警）" % name,
        "    from (v1 清单记录的 sha256) = %s" % cur,
        "    to   (当前磁盘 sha256)      = %s" % now,
        "    git 里该文件只有一个 blob 且等于 to，from 从未进过任何提交 "
        "—— 没有独立证人。",
        "    迁移到 v2 会把 from 写进 first_registered_sha256 并打上 %s 标记；"
        "修订链 amendments[0].from 会以它为起点。" % PROV_MIGRATED,
    ]


def carry_over_entry(olde, disk_row):
    """把一条旧登记搬进 v2 schema。**绝不改变 sha256**。

    `first_registered_sha256` 取旧条目自己的 `first_registered_sha256`；
    v1 条目没有这个字段，取它记录的 `sha256` —— 那是它当初登记的值，
    不是现在重新采信磁盘得到的值。

    **2026-10-02 实测踩过（静默数据丢失）**：本函数原来执行
    `e.update(_entry_common(disk_row))`，而 `_entry_common` 里带 `sha256`,
    于是「从磁盘重新采信」被无条件施加到**每一条**已登记条目上。
    `--update` 侥幸没事（闸 1 会先拒绝），但 `--amend` 没有这层闸 ——
    实测：4 条不符项里 `--amend` 其中 1 条，另外 3 条的 sha256 被静默改写，
    改完后 verify 报告「0 条不符」，而那 3 条既没被修订、也没有 reason/at。
    现在只刷新描述性字段,sha256 由调用方按「这条到底改没改」显式决定。

    **2026-10-03 追加（C′）**：v1 条目回填出来的 first_registered_sha256
    是**不可验证**的（见上面 PROV_* 的实测前提），所以同时打上
    `first_registered_provenance = v1-migrated-unverified`。
    """
    e = dict(olde)
    e.update(_entry_descriptive(disk_row))
    migrated_from_v1 = "first_registered_sha256" not in olde
    e.setdefault("first_registered_sha256", olde.get("sha256"))
    # 只在**确实是**从 v1 回填时才标 unverified；已有 provenance 的照旧保留。
    e.setdefault("first_registered_provenance",
                 PROV_MIGRATED if migrated_from_v1 else PROV_WITNESSED)
    e.setdefault("registered_at", None)
    e.setdefault("amendments", [])
    e["amend_count"] = len(e["amendments"])
    return e


def build_manifest(disk, old=None, new_names=()):
    """按当前磁盘内容生成清单数据结构。

    参数:
      disk       磁盘扫描结果 {name: (sha256, nb, rb, lines)}
      old        旧清单（None = 从零重建）
      new_names  **只有这些名字**允许作为新增登记写进去。其余条目从 old 原样搬运。

    这个参数是闸 1 的实现:调用方必须先确认 new_names 里的每一份都过了复现闸,
    build_manifest 本身不会替调用方决定。
    """
    oldf = (old or {}).get("files", {})
    files = {}
    for name in sorted(disk):
        olde = oldf.get(name)
        if olde is not None:
            # 已登记：原样搬历史，只刷新 bytes/lines（这两个是纯描述信息）。
            files[name] = carry_over_entry(olde, disk[name])
        elif name in new_names:
            files[name] = dict(
                _entry_common(disk[name]),
                first_registered_sha256=disk[name][0],
                # 新登记是**当场**发生的，我们看着它写下的 —— 有证人。
                # 与 v1 回填的「没证人」区别开，否则这个字段没有判别力。
                first_registered_provenance=PROV_WITNESSED,
                registered_at=now_iso(),
                amend_count=0,
                amendments=[],
            )
        # 既不在 new_names 又不在 oldf 的：调用方漏了。刻意不静默登记 ——
        # 「漏了就漏掉，下一轮 verify 会报未登记」比「悄悄写进去」安全。
    return {
        "manifest_version": MANIFEST_VERSION,
        "algorithm": ALGORITHM,
        "normalization": NORMALIZATION,
        "scope": "test/*.expected (非递归,与 ci_check.py discover() 同口径)",
        "hash_is_over": "CRLF→LF 归一后的字节,故与机器无关"
                        "(core.autocrlf / .gitattributes eol=lf 不会造成假 P0)",
        "append_only": "files[*].first_registered_sha256 永不改变;"
                       "files[*].amendments 只追加;"
                       "`--update` 不再能改已登记条目的 sha256(改哈希只能走 --amend)",
        "provenance": {
            "field": "files[*].first_registered_provenance",
            "values": {
                PROV_WITNESSED: "在 v2 下当场登记，有证人（工具自己写下的）",
                PROV_MIGRATED: "从 v1 清单单一来源回填，**没有独立证人**"
                               "（git 里该文件只有一个 blob 且等于当前值）",
            },
            "missing": "老工具写的条目没有此字段 = 未知；不据此发警告，"
                       "只在 first_registered_sha256 != sha256 时才提示",
            "why": "v1 没有修订记录，所以从 v1 回填出来的「首次登记值」"
                   "既可能是真的首次值、也可能是 v1 期间被 --update 覆盖后的值，"
                   "从清单里无法区分。把它标成 unverified 是为了不让后续的"
                   " amendments[0].from 建在一个未经证实的值上却看不出来。",
        },
        "legit_change_flow": [
            "1. 改 .expected (或 gen_expected.py --force / mkexpected.py --force)",
            "2a. 新增基线(磁盘有清单无): python test\\verify_expected_manifest.py --update",
            "2b. 修订基线(清单有磁盘已改): python test\\verify_expected_manifest.py --amend <name> --reason \"<理由>\"",
            "3. 提交时同时包含 .expected 与本清单的改动",
        ],
        "update_command": "python test\\verify_expected_manifest.py --update   # 仅新增",
        "amend_command": "python test\\verify_expected_manifest.py --amend <name> --reason \"<理由>\"",
        "count": len(files),
        "files": files,
    }


def write_manifest(man):
    with open(MANIFEST, "w", encoding="utf-8", newline="\n") as f:
        json.dump(man, f, ensure_ascii=False, indent=2, sort_keys=False)
        f.write("\n")


def load_manifest():
    """读清单。返回 (man, err)。err 非 None 表示「无法校验」,一律 P0。"""
    if not os.path.exists(MANIFEST):
        return None, "清单文件不存在: %s（无法校验 ≠ 通过）" % MANIFEST
    try:
        with open(MANIFEST, "r", encoding="utf-8") as f:
            man = json.load(f)
    except (ValueError, OSError) as e:
        return None, "清单无法解析: %s（%s）" % (MANIFEST, e)
    if not isinstance(man, dict) or "files" not in man:
        return None, "清单结构非法: 缺少 files 字段"
    if man.get("algorithm") != ALGORITHM:
        return None, ("清单算法不符: 清单写的是 %r，本脚本只认 %r"
                      % (man.get("algorithm"), ALGORITHM))
    if not isinstance(man["files"], dict):
        return None, "清单结构非法: files 不是对象"
    return man, None


# ═════════════════════════════════════════════════════════════════════
# 闸 1：v2 不变量自检。verify 模式查它；被绕过时它兜底。
# ═════════════════════════════════════════════════════════════════════

def check_entry_invariants(name, e):
    """返回问题列表（空 = 通过）。

    这一组等式把「哈希只能经 --amend 变化」变成可检验的性质:
    有人直接编辑 JSON 把 sha256 换成新值,却没在 amendments 里留链,
    至少有一条对不上 → P0。
    """
    bad = []
    if "first_registered_sha256" not in e or "amendments" not in e:
        return []            # v1 条目,由 schema 检查统一报,不在这里重复
    first = e.get("first_registered_sha256")
    cur = e.get("sha256")
    ams = e.get("amendments")
    if not isinstance(ams, list):
        return ["amendments 不是数组（手工改坏了）"]
    if e.get("amend_count") != len(ams):
        bad.append("amend_count=%r 与 amendments 的实际长度 %d 不符"
                   % (e.get("amend_count"), len(ams)))
    for i, a in enumerate(ams):
        if not isinstance(a, dict):
            bad.append("amendments[%d] 不是对象" % i)
            continue
        if not (a.get("reason") or "").strip():
            bad.append("amendments[%d].reason 为空 —— 修订必须写理由" % i)
        if not (a.get("at") or "").strip():
            bad.append("amendments[%d].at 为空 —— 修订必须留时间戳" % i)
    if not ams:
        if cur != first:
            bad.append("sha256(%s…) 与 first_registered_sha256(%s…) 不同，"
                       "但 amendments 是空的 —— 有人手工改了清单绕过 --amend"
                       % ((cur or "?")[:12], (first or "?")[:12]))
    else:
        if ams[0].get("from") != first:
            bad.append("amendments[0].from(%s…) 不等于 first_registered_sha256(%s…) —— "
                       "修订链没有从首次登记接上"
                       % ((ams[0].get("from") or "?")[:12], (first or "?")[:12]))
        for i in range(len(ams) - 1):
            if ams[i].get("to") != ams[i + 1].get("from"):
                bad.append("amendments[%d].to(%s…) 与 amendments[%d].from(%s…) 断链"
                           % (i, (ams[i].get("to") or "?")[:12],
                              i + 1, (ams[i + 1].get("from") or "?")[:12]))
        if ams[-1].get("to") != cur:
            bad.append("amendments[-1].to(%s…) 不等于当前 sha256(%s…) —— "
                       "哈希变了但链尾没跟上"
                       % ((ams[-1].get("to") or "?")[:12], (cur or "?")[:12]))
    return bad


# ═════════════════════════════════════════════════════════════════════
# 闸 2（2026-10-02 换判据）：登记之前必须证明「输出是单一的」
# ═════════════════════════════════════════════════════════════════════
#
# 为什么换判据（这不是收紧阈值，是换了**问题**）
# ----------------------------------------------
# 旧闸 2 问的是「这份基线跑不跑得出来」（`reproduce_expected`）。
# 那是**必要**条件，当不了**充分**条件：一次尝试通过的概率是 (1-p)，
# p=0.05 的抖动用例有 95% 概率被放行 —— 而且放行之后就进了清单，
# 那个「还没人审」的标记从此不可恢复。
#
# 实测口径更正：`--reproduce-retries`（默认 3）**只在 verify 路径被消费**
# （1266 行那处 `for _ in range(args.reproduce_retries)`）。
# `--update` 的闸 2 一次重试都没有。所以旧闸 2 连「3 次重试」都不是。
#
# 新闸 2 问的是另一个问题：**这个用例的输出是不是单一的**。
# 判据不另发明，直接复用 `test/verify_stability.py`：
# 枚举确定性配置网格（gc 两套 × VM 两套 × arena 三档 = 8 格）× 每格 R 次，
# 按归一化后的输出**内容**分类，要求模态集合基数 == 1。
# 网格里每格走的是**结构上不同的代码路径**，所以只在其中一格出现的模态
# 是被**确定性**抓到的，不依赖 p 阈值；随机轴只抓同一格内的时序抖动。
#
# 两道闸的关系：闸 2（单模态）过了**不代表**能跑出这份 .expected，
# 所以 `reproduce_expected` 保留为**闸 3**，仍然必须过。
# 闸 3 也不再是充分条件（它只跑一次）。两道都过才登记。
#
# 刻意**没有**加 `--skip-stability` 之类的后门：能绕开这道闸的开关
# 就是当初那个缺陷本身。任何时候想降低判据，只能改网格/次数并留下 diff。

STABILITY_CELLS_DEFAULT = 0      # 0 = 全部 8 格

# 8 格 × 668 = 5344 样本/例（2026-10-03 从 24 → 200 → **668**，用户裁定 668）。
#
# 定 668 的依据是**实测**，不是估算。`test_goroutine` 实测抖动率
# p = 11/1600 = 0.006875（1600 样本 / 11 种形态）。漏检概率 (1-p)^N：
#
#     每格次数  总样本   完全相关(现实)  独立(乐观)   实测 s/例
#         24      192        0.848        0.266         3.4
#        200     1600        0.252        0.000016     14.1
#        400     3200        0.062        ~0           29.2
#   ->   668     5344        0.010        ~0           50.4   <- 默认
#
# 为什么取 668 而不是 200（裁定理由，记录在此以免又被下调）：
#   200/格下**完全相关**假设仍有 25.2% 误判率 —— **四次里有一次**把正确代码判红。
#   一个四分之一概率误红的「闸」不是闸。本项目全部工作的目的就是消灭假绿，
#   **不能在最后一环引入假红**。668/格把现实假设下的误判率压到 1.0%。
#
# 为什么按「完全相关」定而不是按「独立」定：
#   「8 格互相独立」**几乎肯定不成立** —— 8 个 case 共用同一个编译器、同一台
#   机器、同一个进程启动路径，抖动机制很可能是系统性相关的而不是独立的。
#   独立假设在 24/格就给出 0.266，若拿它定标准就会一直停在明显不够的档位。
#   两个假设**都**印出来，完全相关的印在前（它是现实假设），但定标准用现实那个。
#
# 代价：50.4 秒/用例（并发 12，实测墙钟）。17 项全登记串行 ≈ 13.4 分钟，
# 并行后墙钟远小于此。**降低判据只能改这个常量并留下 diff**，不许加跳过开关。
STABILITY_REPS_DEFAULT = 668
STABILITY_JOBS_DEFAULT = 12

# 头部长度比较时用的**参考抖动率**：给「本次 reps 低于默认」那行一个可算的 p。
# 明确标成参考值，不冒充成实测 —— 逐例实测值由 `stability_miss_report` 现算。
STABILITY_REF_P = 11.0 / 1600.0      # = 0.006875，test_goroutine 实测


def stability_cells(n_cells=None):
    """取网格的前 N 格。0/None = 全部 8 格。返回 [(label, argv), ...]。

    只取 `GRID_BASE`，**不含** `--max-heap` 那两格 —— 见 verify_stability.py:81-90：
    对 `nogc_oom_*` 来说 `--max-heap` 不是中性扰动，而是**被测对象本身**
    （见 nogc_oom_controlled.eko:39 的约定），放进来是拿错误的尺子量东西。
    """
    cells = list(_vs.GRID_BASE)
    if n_cells:
        cells = cells[:n_cells]
    return cells


def stability_decision(res):
    """**纯函数**：`run_case` 的结果 -> (ok, kind, detail)。

    不跑进程、不读磁盘、不看时间。单独拆出来是为了让「判据本身可证伪」
    这件事**可测**：反向自检直接构造 `run_case` 形状的假结果喂进来，
    看它到底判通过还是判拒绝，而不必真跑一遍用例去间接观察。

    判定顺序刻意是「先看能不能跑，再看模态，最后才看匹不匹配基线」：
    跑不起来的用例谈不上稳不稳；单模态但与 .expected 不一致是**漂移**，
    那是 --amend 的账，不是 --update 的账 —— 但同样**不许**在这里登记，
    因为登记一份程序跑不出来的文件，等于把一份错的基线写进清单。
    """
    n_bad = len(res.get("bad") or [])
    total = res.get("total", 0) + n_bad
    if n_bad:
        kinds = sorted({str(b[1]).split(":")[0] for b in res["bad"]})
        return False, "runtime", ("%d/%d 次非零退出或超时（%s）—— 跑不出来的用例"
                                  "不能当基线" % (n_bad, total, ",".join(kinds)))
    modes = res.get("modes", 0)
    if modes == 0:
        return False, "no-output", ("全部 %d 次运行都失败，没有任何输出可分类"
                                    % total)
    if modes > 1:
        parts = []
        for d in (res.get("mode_detail") or [])[:4]:
            parts.append("占比%.3f raw形态%d 格=%s"
                         % (d["share"], d["raw_forms"], ",".join(d["cells"])))
        return False, "multimodal", (
            "归一后出现 %d 种输出（%d 样本）：%s —— 输出不是单一的，"
            "登记其中任何一条都是把一次随机交错固化成黄金"
            % (modes, total, " / ".join(parts)))
    v = res.get("verdict")
    if v == "mismatch":
        return False, "drift", ("单模态，但与磁盘上的 .expected 不一致 —— "
                                "这是基线漂移不是抖动，走 --amend（需 --reason），"
                                "不要走 --update")
    if v in ("stable", "single-mode"):
        return True, "single-mode", ("模态基数=1，%d/%d 样本同一份输出：%s"
                                     % (res.get("total", 0), total, res.get("why", "")))
    return False, "unknown", "run_case 给出无法归类的 verdict=%r" % (v,)


def stability_gate(name, cells, reps, jobs, eko_bin=None):
    """对一份待登记的 .expected 跑单模态判据。

    返回 (ok, kind, detail, raw_result)。`raw_result` 是 verify_stability 的
    原始结果字典，交给 `stability_miss_report` 算漏检概率 —— 判定和
    概率报告用的是**同一份数据**，不是各算一遍。
    """
    eko_bin = eko_bin or EKO
    if not os.path.exists(eko_bin):
        return False, "runtime", ("被测 exe 不存在: %s（设 $env:EKO_BIN）"
                                  % disp_rel(eko_bin)), None
    base = name[:-len(".expected")] if name.endswith(".expected") else name
    src = os.path.join(TESTDIR, base + ".eko")
    if not os.path.exists(src):
        return False, "orphan", ("没有同名 .eko（%s），无法判定稳定性 —— "
                                 "它本身就是孤儿基线" % (base + ".eko")), None
    old_eko = _vs.EKO
    _vs.EKO = eko_bin          # 保证两道闸测的是**同一个** exe
    try:
        res = _vs.run_case(src, cells, reps, jobs)
    finally:
        _vs.EKO = old_eko
    ok, kind, detail = stability_decision(res)
    return ok, kind, detail, res


def _reps_for(miss, p):
    """要达到目标漏检概率，每格需要重复几次。p=0 时返回 None（数学上不可达）。

    ⚠️ 这里防的是浮点 ceil 陷阱：理论值恰好是整数时，IEEE 双精度可能算出
    整数+1e-13，直接 ceil 就多一整轮，而多一轮是白跑一轮。所以先舍入再 ceil。
    （另注：**别把 p 四舍五入后再代进来** —— 自检实测 p=11/1600=0.006875 时
    要 668 次，抄成 0.00687 就变 669 次。p 从观测计数算，别从抄来的小数算。）
    """
    if p <= 0:
        return None
    if p >= 1:
        return 0
    import math
    val = math.log(miss) / math.log(1.0 - p)
    return int(math.ceil(round(val, 9)))


def stability_miss_report(res, reps, n_cells):
    """逐例的漏检概率。**用这个用例自己实测出来的数据**，不用全局常数。

    为什么不能印一个固定的 (1-p)^N：那个 p 是别人的用例量出来的。
    一个用例抖动率 0.0069、另一个 0.3，印同一个数等于对它们说同样的话，
    而事实不是。所以这里从 `run_case` 的结果里现算。

    两种假设都印，而且**完全相关印在前面**（2026-10-03 用户裁定）：
    「8 格互相独立」这个假设**几乎肯定不成立** —— 8 个 case 共用同一个
    编译器、同一台机器、同一个进程启动路径，抖动机制很可能是系统性相关的。
    所以完全相关那一列才是本项目的**现实假设**，它必须先被读到：

      · 完全相关：8 格同步抖动，有效样本量只剩「每格次数」 → (1-p)^(每格次数)
      · 独立假设：8 格各自独立，样本量 = 格数 × 每格次数 → (1-p)^(格数×次数)

    只印独立假设那一个数 = 又一个 38/39（挑对自己有利的那个假设印出来）。

    单模态（本次没抓）时 **观测到的次模态比例是 0，但那不等于 p=0** ——
    「跑通了」不等于「稳定了」。所以此时用 **rule of three**：
    N 次全落在主模态，只能推出真实 p 的 95% 上界 p < 3/N。
    印上界对应的漏检概率，才是对这次观测诚实的说法。

    返回值是给人看的若干行字符串。
    """
    out = []
    total = (res.get("total") or 0) + len(res.get("bad") or [])
    modes = res.get("modes") or 0
    det = res.get("mode_detail") or []

    if modes > 1 and det:
        # 真抓到了：次模态占比就是实测 p。
        share = max(d["share"] for d in det[1:]) if len(det) > 1 else det[0]["share"]
        p_src = "实测次模态占比"
    elif total > 0:
        # 没抓到：只能给上界。
        p_ub = 3.0 / total
        share = p_ub
        p_src = "未观测到次模态 -> rule of three 95%% 上界 p<%.5f" % p_ub
    else:
        return ["（无样本，漏检概率不适用）"]

    p = min(share, 0.999999)
    n_tot = n_cells * reps
    m_ind = (1.0 - p) ** n_tot
    m_cor = (1.0 - p) ** reps

    out.append("漏检概率（p 来源: %s）" % p_src)
    # 完全相关**在前**：它是本项目的现实假设，读的人先看到它。
    #
    # ⚠️ 用 rule of three（没抓到次模态）时，这两个数是**下界**，不是「概率」。
    # 因为 miss = (1-p)^N 关于 p **单调递减**：观测到 0 次次模态只能推出
    # p < 3/N，代这个**上界**进去得到的是**最小**可能的漏检概率。所以：
    #     「漏检概率 >= 0.6872」 —— 真实值只可能更高。
    # 这个方向性必须写出来，否则 0.6872 会和「668/格 = 1.0%」的定标依据
    # 看起来互相矛盾（其实不矛盾：一个只在定标 p=0.006875 下成立，
    # 一个是本次观测能推出的最乐观读数）。
    tail = ""
    if p_src.startswith("未观测到"):
        tail = "   <- **下界**：真实漏检概率只会更高，不会更低"
    out.append("  [现实假设] 完全相关 (1-p)^%d(每格次数) = %.4f%s"
               % (reps, m_cor, tail))
    out.append("  [乐观假设] 独立     (1-p)^%d(格数%d×每格%d) = %.4f%s"
               % (n_tot, n_cells, reps, m_ind, tail))
    n_need = _reps_for(0.01, p)
    if n_need is None:
        out.append("  要把漏检概率压到 <=1%%: 完全相关假设下**样本内不可能达成**"
                   "（本次未观测到次模态，只能给上界）")
    else:
        # 独立假设：有效样本量是**总数**，所以要的是「总数 >= n_need」，
        #           摊到每格 = ceil(n_need / 格数)。
        # 完全相关：有效样本量只有**每格次数**，所以每格本身就得 >= n_need。
        # （这两个数差一个格数倍。之前这里两个变量取了同一个值，
        #   于是印出「两个假设都要每格 293 次」—— 那是错的，独立假设只要 37。）
        per_cell_indep = int(math.ceil(n_need / float(n_cells)))
        out.append("  要把漏检概率压到 <=1%%（**按完全相关算**）: 每格>=%d 次"
                   "(总 %d)；独立假设下只要每格>=%d 次(总 %d)"
                   % (n_need, n_need * n_cells,
                      per_cell_indep, per_cell_indep * n_cells))
    return out


# ═════════════════════════════════════════════════════════════════════
# --update：只登记新增。**不改任何已登记条目的哈希。**
# ═════════════════════════════════════════════════════════════════════

def cmd_update(args, say):
    disk = scan_expected()
    old, err = load_manifest()
    oldf = (old or {}).get("files", {})

    unverified_new = [n for n in sorted(disk) if n not in oldf]
    changed, removed = [], []
    for n in sorted(disk):
        if n in oldf and oldf[n].get("sha256") != disk[n][0]:
            changed.append((n, oldf[n].get("sha256"), disk[n][0]))
    for n in sorted(oldf):
        if n not in disk:
            removed.append(n)

    say("原清单 %d 个 → 现磁盘 %d 个" % (len(oldf), len(disk)))
    if err:
        say("清单原状态: %s" % err)
    for n in removed:
        say("  移除 %-34s（磁盘上已不存在）" % n)
    # 循环变量刻意不叫 old/new —— `old` 在上面是整份旧清单,同名会把 build_manifest 的
    # 入参变成一个哈希字符串。踩过一次,别再踩。
    for cname, csha, dsha in changed:
        say("  改动 %-34s %s → %s" % (cname, (csha or "?")[:12], (dsha or "?")[:12]))

    # ── --only：把「登记哪些」这件事从「全都要」收窄到「点名的那些」 ──
    #
    # 为什么需要它：`unverified_new` 是**磁盘上全部**未登记的 `.expected`。
    # 本仓库现在有 17 个这样的文件，其中混着「已经审过的」和「碰都不能碰的」
    # （`nogc_eq_chan` 曾是已知抖动对照）。一次 `--update` 会把它们**全部**登记，
    # 于是「17 条还没人审」永久变成「89 条和老的没两样」——**那个标记不可恢复**。
    # 过滤器让「只登记我审过的那几条」成为一个能说出口的意图。
    if args.only:
        wanted = []
        for a in args.only:
            n = a if a.endswith(".expected") else a + ".expected"
            if n not in wanted:
                wanted.append(n)
        problems = []
        for n in wanted:
            if n in oldf:
                problems.append(
                    "%s 已在清单里（清单 sha256=%s…）—— 已登记条目不走 --update，"
                    "要改它走 --amend %s --reason \"<为什么>\""
                    % (n, (oldf[n].get("sha256") or "?")[:12], n))
            elif n not in disk:
                problems.append(
                    "%s 在磁盘上不存在 —— 没有可登记的基线"
                    % n)
        if problems:
            say("")
            say("拒绝执行：`--only` 点名了 %d 个无法登记的目标。"
                % len(problems))
            for p in problems:
                say("  - %s" % p)
            say("")
            say("`--only` 不做「猜你想登记什么」：点名了却登记不了就是**错误**,")
            say("不是「跳过」。静默跳过会让一次拼错的名字变成一次悄悄的空操作。")
            say("清单未改动。")
            # C′：被点名的已登记条目若带着「不可验证的首次登记值」，在这里喊出来 ——
            # 「已被拒绝」也是一次触碰，而迁移恰恰会让这个标记从无变有。
            for n in wanted:
                for ln in (provenance_warning(n, oldf[n], disk)
                           or _provenance_warning_v1_view(n, oldf[n], disk)):
                    say("  " + ln)
            return 2

        keep = set(wanted)
        skipped = [n for n in unverified_new if n not in keep]
        unverified_new = [n for n in unverified_new if n in keep]
        if skipped:
            say("")
            say("`--only` 已启用：本次**只**登记点名的 %d 个。"
                % len(unverified_new))
            say("明确跳过（磁盘上有 .expected、未登记、但没被点名）%d 个:"
                % len(skipped))
            for n in skipped:
                say("  - %-38s 跳过（未点名；要去掉它的红榜请把它列进 --only）"
                    % n)
            say("")
            say("（上面这 %d 个在清单里依然缺登记，`verify` 仍会按 P0 报它们。"
                "跳过不等于放过。）" % len(skipped))

    # ── 闸 1：已登记且哈希不同的条目,这里一律不碰 ──
    if changed:
        say("")
        say("拒绝写入 —— 以下已登记条目的哈希与清单不同:")
        for cname, csha, dsha in changed:
            say("  %-34s 清单 %s → 磁盘 %s" % (cname, (csha or "?")[:12], (dsha or "?")[:12]))
        say("")
        say("`--update` 只登记新文件,不改已登记条目(append-only)。")
        say("要修订已有基线,改走:")
        for cname, csha, dsha in changed:
            say("  python test\\verify_expected_manifest.py --amend %s --reason \"<为什么这是对的>\"" % cname)
        say("")
        say("（`--amend` 会先用基线 exe 实跑复现,复现不了也拒绝写入。）")
        return 2

    # ── 闸 2：新增的每一份都必须证明「输出是单一的」 ──
    #    闸 3：还得能被基线 exe 跑出这份 .expected（保留原判据，降为必要条件）
    cells = stability_cells(args.stability_cells)
    n_samples = len(cells) * args.stability_reps
    verified = []
    if unverified_new:
        say("")
        say("待登记的新增 %d 个。逐个过**两道**闸（顺序有讲究:先证单一,再证能跑通）:"
            % len(unverified_new))
        say("")
        say("  闸 2 = 单模态判据（复用 test/verify_stability.py 的网格枚举，不另写一套）")
        say("    网格 %d 格 × 每格 %d 次 = 每例 %d 个样本，并发 %d"
            % (len(cells), args.stability_reps, n_samples, args.stability_jobs))
        for lbl, argv in cells:
            say("      %-24s %s" % (lbl, " ".join(argv)))
        say("    判定: 归一后模态集合基数 == 1 才算过（>1 = multimodal 拒;")
        say("          非零退出/超时 = runtime 拒; 单模态但与 .expected 不符 = drift 拒）")
        say("    exe: %s" % disp_rel(EKO))
        say("    exe sha256 = %s" % (sha256_file(EKO) if os.path.exists(EKO) else "(不存在)"))
        say("    检出能力: 网格内**确定性可达**的模态必然抓到(与 p 无关);")
        say("              同一格内的残余抖动按每例逐条报告（见下），")
        say("              用的是**该用例自己**的实测数据，不是全局常数。")
        # 覆盖 --stability-reps 时必须把代价说清楚。只印「默认是多少」不够 ——
        # 有人为了快而传一个小的，然后忘了自己已经放弃了误判率保证。
        # 这跟 38/39 同一个病：**让人有机会在不知情的情况下用了另一个口径**。
        if args.stability_reps != STABILITY_REPS_DEFAULT:
            p_ref = STABILITY_REF_P
            m_now_cor = (1.0 - p_ref) ** args.stability_reps
            m_now_ind = (1.0 - p_ref) ** (len(cells) * args.stability_reps)
            m_def_cor = (1.0 - p_ref) ** STABILITY_REPS_DEFAULT
            say("")
            if args.stability_reps < STABILITY_REPS_DEFAULT:
                say("    ⚠ 本次 reps=%d，**低于默认 %d** —— 你放弃了误判率保证:"
                    % (args.stability_reps, STABILITY_REPS_DEFAULT))
                say("      完全相关漏检概率 = %.4f（默认 %d 档是 %.4f）；"
                    "四次里有约 %.0f 次会把抖动基线放行"
                    % (m_now_cor, STABILITY_REPS_DEFAULT, m_def_cor,
                       m_now_cor * 4))
                say("      独立假设下 = %.4f（这一列是乐观的，**不作为定标依据**）"
                    % m_now_ind)
                say("      上述按参考抖动率 p=%.6f（%s 实测）估算；"
                    "逐例实测值见下方每例的漏检概率段。"
                    % (p_ref, "test_goroutine"))
                say("      要恢复 <=1%% 的现实保证：--stability-reps %d"
                    % STABILITY_REPS_DEFAULT)
            else:
                say("    本次 reps=%d，**高于默认 %d** —— 完全相关漏检概率 = %.4f"
                    "（默认档 %.4f）；按参考 p=%.6f 估算，更慢更保险。"
                    % (args.stability_reps, STABILITY_REPS_DEFAULT,
                       m_now_cor, m_def_cor, p_ref))
                say("      独立假设下 = %.4f。逐例实测值见下方每例的漏检概率段。"
                    % m_now_ind)
        say("")
        say("  闸 3 = 能跑通（reproduce_expected，两个 GC 后端逐字节复现）")
        say("")
        for n in unverified_new:
            ok2, kind2, det2, res2 = stability_gate(n, cells, args.stability_reps,
                                                    args.stability_jobs)
            say("  [闸2 %s] %-34s %s"
                % ("过   " if ok2 else "拒绝 ", n, det2))
            for ln in stability_miss_report(res2, args.stability_reps, len(cells)):
                say("          %s" % ln)
            if not ok2:
                if kind2 == "drift":
                    say("          └─ 处置: 这是漂移不是抖动 -> "
                        "python test\\verify_expected_manifest.py --amend %s "
                        "--reason \"<为什么这是对的>\"" % n)
                continue
            ok3, det3 = reproduce_expected(n, say=say)
            say("  [闸3 %s] %-34s %s"
                % ("过   " if ok3 else "拒绝 ", n, det3))
            if ok3:
                verified.append(n)

    if not verified and unverified_new:
        say("")
        say("拒绝写入：没有任何新增项同时通过闸 2(单模态)与闸 3(能跑通)。清单未改动。")
        return 2

    man = build_manifest(disk, old, verified)

    if args.dry_run:
        say("")
        say("--dry-run：以上均为将要发生的变更，**未写盘**。")
        return 0

    # ── 闸 3（2026-10-02 新增）：显式人工确认 ─────────────────────────────
    #
    # 位置在**复现闸之后、写盘之前** —— 不是在最前面。理由：确认必须针对
    # **最终名单**，也就是「真的通过了复现的那些」。放在最前面的话，人确认的
    # 是一份还没验证的意向清单，中间还会被复现闸改掉 —— 确认就名不副实了。
    #
    # 为什么这条有必要：闸 1/闸 2 管的是「准不准」，管不了「该不该现在做」。
    # 闸 2 只证明「这些基线能被基线 exe 逐字节复现」，它**无法证明**这个基线
    # 是人审过的。而「未审基线」正是这个机制要长期保留标记的东西 ——
    # 一旦有人顺手跑一次 `--update` 把它们全登记了，17 条「还没人审」就永久
    # 变成 89 条「和老的没两样」，那个标记不可恢复。所以把「确认」也变成
    # 一个需要主动敲字的动作。
    #
    # **不给 `--yes` 之外的自动化通道**：非交互式（CI / 流水线）下没有 tty，
    # 于是 `--update` 直接拒绝。这是有意的 —— 流水线里批量登记基线这件事
    # 本身就不该是顺手能做的。真要批量，正确做法是先 `--dry-run` 人工看名单。
    if verified or removed:
        if not args.yes:
            say("")
            say("=" * 72)
            say("闸 3：需要显式人工确认才会写盘。")
            say("=" * 72)
            say("将要登记 %d 个 / 移除 %d 个僵尸条目。确认名单无误后重跑："
                % (len(verified), len(removed)))
            for n in verified:
                say("  + %s" % n)
            for n in removed:
                say("  - %s" % n)
            say("")
            if sys.stdin.isatty():
                try:
                    ans = input("确认请输入 UPDATE（其它任何输入都取消）: ")
                except (EOFError, KeyboardInterrupt):
                    ans = ""
                if ans.strip() != "UPDATE":
                    say("")
                    say("未收到 UPDATE（或输入被中断）。清单未改动。")
                    return 2
            else:
                say("当前 stdin 不是交互式终端，无法征求确认 -> 拒绝执行。")
                say("")
                say("这是有意的：非交互场景下的 --update 应该是「跑不通」的，")
                say("因为它登记的是「已被人审过的真相」，而自动化跑不了「审」。")
                say("")
                say("人工看完名单后重跑：")
                say("  python test\\verify_expected_manifest.py --update --yes")
                say("")
                say("只想看会发生什么、绝不写盘：")
                say("  python test\\verify_expected_manifest.py --update --dry-run")
                return 2

    if verified or removed:
        write_manifest(man)
        say("")
        say("已登记 %d 个新文件，移除 %d 个僵尸条目。"
            "已登记条目的 sha256 一个字节都没动。" % (len(verified), len(removed)))
    else:
        say("")
        say("无需变更。")
    say("提醒：本命令只写清单，不碰任何 .expected。")
    if old is not None and old.get("manifest_version", SCHEMA_WITHOUT_HISTORY) < MANIFEST_VERSION:
        say("清单已从 schema v%d 升级到 v%d（first_registered_sha256 取的是"
            "旧条目自己记的值，不是重新采信磁盘）。"
            % (old.get("manifest_version", SCHEMA_WITHOUT_HISTORY), MANIFEST_VERSION))
    return 0


# ═════════════════════════════════════════════════════════════════════
# --amend：修订已登记基线。复现闸 + 理由 + 追加历史。
# ═════════════════════════════════════════════════════════════════════

def cmd_amend(args, say):
    name = args.amend
    if not name.endswith(".expected"):
        name = name + ".expected"

    reason = (args.reason or "").strip()
    if len(reason) < MIN_REASON_CHARS:
        say("拒绝：`--reason` 至少 %d 个字（当前 %d 个）。"
            "修订理由是这个机制里唯一不能自动生成的东西 —— "
            "写不出来通常意味着这次修订还没想清楚。"
            % (MIN_REASON_CHARS, len(reason)))
        return 2
    if reason.lower() in PLACEHOLDER_REASONS:
        say("拒绝：`--reason` 是占位词（%r），不含任何信息。" % reason)
        return 2

    old, err = load_manifest()
    if err:
        say("拒绝：%s" % err)
        return 2

    disk = scan_expected()
    oldf = old.get("files", {})
    if name not in disk:
        say("拒绝：磁盘上没有 %s。新增基线请用 `--update`，不要用 `--amend`。" % name)
        return 2
    if name not in oldf:
        say("拒绝：%s 还不在清单里（未登记）。新增基线请用 `--update`。" % name)
        return 2

    old_sha = oldf[name].get("sha256")
    new_sha = disk[name][0]
    if old_sha == new_sha:
        say("%s 的清单哈希与磁盘一致，无需修订。" % name)
        return 0

    say("修订 %s" % name)
    say("  from %s" % old_sha)
    say("  to   %s" % new_sha)
    say("  reason: %s" % reason)
    # C′：被触碰的条目若带着「不可验证的首次登记值」，先喊出来再写。
    # 注意用 v1 回退：**迁移之前** provenance 字段还不存在，而这恰恰是最该喊的时点。
    for ln in (provenance_warning(name, oldf[name], disk)
               or _provenance_warning_v1_view(name, oldf[name], disk)):
        say("  " + ln)
    say("")
    say("闸 2：用基线 exe 复现（两个后端都要逐字节相同）")
    say("  exe: %s" % disp_rel(EKO))
    ok, detail = reproduce_expected(name, say=say)
    say("  [%s] %s" % ("OK  " if ok else "拒绝", detail))
    if not ok:
        say("")
        say("拒绝写入。清单未改动。")
        say("如果这份 .expected 确实是对的（程序当前跑不出它），那问题在程序侧，")
        say("不在基线侧 —— 别用 --amend 把它按下去。")
        return 2

    entry = carry_over_entry(oldf[name], disk[name])
    # carry_over_entry 现在只刷 bytes/lines；**sha256 必须由本命令显式改** ——
    # 因为「这条被修订了、所以它的基线要更新」是本命令**唯一**被授权的改动。
    entry["sha256"] = new_sha
    # first_registered_sha256 与 amendments 原样保留。
    entry["amendments"] = list(entry.get("amendments", [])) + [{
        "from": entry["first_registered_sha256"],
        "to": new_sha,
        "at": now_iso(),
        "reason": reason,
    }]
    entry["amend_count"] = len(entry["amendments"])
    if args.verify_ekoc:
        entry["verified_by"] = {
            "ekoc_sha256": sha256_file(args.verify_ekoc),
            "gc_modes": list(REPRO_GC_MODES),
        }

    man = build_manifest(disk, old, ())
    man["files"][name] = entry
    man["count"] = len(man["files"])

    # ── 闸 4（2026-10-02 新增）：本命令只许改它被指定的那一条 ─────────────
    #
    # 结构上 carry_over_entry 已经不碰 sha256 了,这里再从**输出**侧复核一遍：
    # 任何一个**不是**本次目标的条目,其 sha256 相对本次读进来的旧清单发生变化，
    # 就拒绝写盘。
    #
    # 为什么不只靠结构保证就够：这道闸是「万一将来有人又动了 carry_over_entry
    # 或 build_manifest」的唯一拦阻 —— 而那个「万一」正是本缺陷当初发生的方式
    # （一个字段集被两处共用,改一处就波及全部 89 条）。既然上一次就是这么漏的,
    # 就不该只靠同一个人的同一个判断力再保证一次。
    collateral = sorted(
        n for n, e in man["files"].items()
        if n != name and e.get("sha256") != (oldf.get(n) or {}).get("sha256")
    )
    if collateral:
        say("")
        say("拒绝写入 —— 本次修订会连带改动 %d 个**未被指定**的条目:"
            % len(collateral))
        for n in collateral:
            say("  %-38s 旧 %s -> 将写入 %s"
                % (n, ((oldf.get(n) or {}).get("sha256") or "?")[:12],
                   (man["files"][n].get("sha256") or "?")[:12]))
        say("")
        say("`--amend` 只修订它被指定的那一条,一个字节都不许碰其它条目。")
        say("其余条目必须**逐条、显式**地修订,每条一次命令、一条理由。")
        say("清单未改动。")
        return 2

    if args.dry_run:
        say("")
        say("--dry-run：以上均为将要发生的变更，**未写盘**。")
        return 0

    write_manifest(man)
    say("")
    say("已追加修订记录。first_registered_sha256 保持 %s 不变。"
        % (entry["first_registered_sha256"] or "?")[:12])
    say("提交时必须同时包含 %s 与本清单的改动。" % name)
    return 0


# ═════════════════════════════════════════════════════════════════════
# findings 的结构化：让「问题总数」由**工具**给出，而不是由人拼
# ═════════════════════════════════════════════════════════════════════
#
# 为什么必须结构化（2026-10-03 实测踩到）：
#   这一轮之前，本脚本**只打印每一条 finding，从不打印总数**，于是「P0 有几个」
#   只能靠人把 `[P0]` 行数一遍 —— 两条线分别报 38 和 39，**两个都是人拼的**，
#   谁都不是工具说的。而 38/39 之差来自「明细展开行算不算一个问题」。
#   一个裸数字正是下一次两条线拼出两个数的原料，所以这里连**计数规则**一起打印。
#
# 「是否独立问题」写在**产生它的地方**，不是事后用正则猜：
#   计入（independent=True）：一类问题一条记
#   不计入：明细展开行（是上一条的展开）、行内复述（是上一条的重述）
#   两者的区别只有写代码的人知道，所以口径必须跟着 finding 一起走。
FINDING_CAT_DOC = {
    "manifest-unreadable": "清单缺失/损坏/算法不符 —— 无法校验 ≠ 通过",
    "schema-version":      "清单 schema < v2 —— 闸 1（append-only 修订史）未生效",
    "hash-mismatch":       "已登记基线哈希与磁盘不符 —— golden 被改动",
    "unregistered":        "磁盘有 .expected 但清单里没有 —— 清单从此漏盯它",
    "zombie":              "清单里有、磁盘上已没有 —— 僵尸条目",
    "orphan-baseline":     ".expected 没有同名 .eko —— 永不生效的基线",
    "exemption-table":     "无基线豁免表自身的问题（少了一条或多了一条）",
    "no-golden":           ".eko 有、.expected 没有，且不在豁免表里",
    "entry-invariant":     "v2 条目不变量被破坏 —— 有人手工改清单绕过 --amend",
    "reproduce-fail":      "--reproduce-all：重试若干次仍内容失配",
    "reproduce-unknown":   "--reproduce-all：基线跑不起来，无法判定",
    "stale-suspicion":     "P1：.expected 比 .eko 旧（mtime 嫌疑，需人判断）",
    "unstable-baseline":   "P1：同一输入两次跑出不同字节（顺序/其它不确定性）",
    "provenance-unverified": "P1：首次登记值无独立证人（C′）—— 它撑着一整条修订链",
    # 非独立：明细展开行，刻意不进总数
    "hash-mismatch-detail": "【非独立】哈希不符的明细展开行，不单独计一个问题",
}


def add_finding(findings, meta, level, msg, cat, independent=True):
    """登记一条 finding，同时登记它的**计数口径**。

    `findings` 保持 `(级别, 消息)` 二元组不变 —— `--json` 的 findings 字段和
    外面按 `for lv, msg in findings` 解包的代码都不受影响。
    `meta` 是等长的 `(类别, 是否独立问题)` 列表。
    """
    findings.append((level, msg))
    meta.append((cat, independent))


def cmd_self_test(args, say):
    """判据的**可证伪自检**。刻意独立于 `--update` 路径。

    为什么不做成 `--update` 每次自动跑：
    它要构造合成的 run_case 结果，代价与真实闸 2 同量级；挂在每次
    `--update` 上会让日常登记的成本翻倍，而自检本来就该在**改判据之后**
    手动跑一次。所以是独立子命令，输出里写明它验的是什么。

    它验三件事：
      1. 判据**既会通过也会拒绝**（不是恒返回通过）—— 用合成的多模态输入。
      2. 漏检概率的算式与 rule-of-three 上界给出的数字是对的。
      3. `summarize_findings` 的计数口径自洽：findings 与 meta 等长、
         明细类被排除在独立总数之外。
    """
    sep = "=" * 74
    say(sep)
    say("判据自检（--self-test）")
    say(sep)
    say("验的是: 判定函数会不会说谎。它**不是**在跑用例 ——")
    say("        用的是构造的 run_case 形状的假结果，所以结论与机器负载无关。")
    say("")

    fails = []

    def expect(desc, got, want, extra=""):
        ok = (got == want)
        if not ok:
            fails.append(desc)
        say("  [%s] %-46s 期望=%-4s 实得=%-4s %s"
            % ("OK  " if ok else "失败", desc, want, got, extra))

    def mk(modes, total, bad, verdict, detail=None):
        d = detail or [{"n": total, "share": 1.0, "cells": ["x"], "raw_forms": 1}]
        return {"modes": modes, "total": total, "bad": bad,
                "verdict": verdict, "why": verdict, "mode_detail": d}

    say("-- 1. 判定函数的方向性（必须既通过又拒绝）--")
    cases = [
        ("单模态且与基线一致", mk(1, 1600, [], "stable"), True),
        ("单模态但无基线可比", mk(1, 1600, [], "single-mode"), True),
        ("★两模态（人工构造）", mk(2, 1600, [], "multimodal"), False),
        ("★五模态（test_goroutine 的形状）", mk(5, 1600, [], "multimodal"), False),
        ("有非零退出", mk(1, 1598, [("c", "rc=1")], "runtime"), False),
        ("全部运行失败", mk(0, 0, [], "no-output"), False),
        ("单模态但与 .expected 不符(漂移)", mk(1, 1600, [], "mismatch"), False),
        ("无法归类的 verdict", mk(1, 1600, [], "bogus"), False),
    ]
    n_acc = 0
    for desc, res, want in cases:
        ok, kind, _d = stability_decision(res)
        expect(desc, "通过" if ok else "拒绝", "通过" if want else "拒绝")
        n_acc += 1 if ok else 0
    say("  -> %d 个输入里通过 %d / 拒绝 %d；"
        % (len(cases), n_acc, len(cases) - n_acc))
    if n_acc == 0 or n_acc == len(cases):
        fails.append("判定方向性：恒通过或恒拒绝")
        say("  !! 判定是**恒定**的 —— 这个判据没有判别力")
    else:
        say("  -> 判定**既通过也拒绝**，不是恒返回通过 ✓")
    say("")

    say("-- 2. 漏检概率算式（(1-p)^N，两个假设）--")
    # 2a. **已抓到次模态**的情形：p 是实测出来的，可以拿已知答案对答案。
    #
    # p 必须用**实测的精确分数**，不能用四舍五入过的数 —— 这个差别是
    # 一整轮：实测 p = 11/1600 = 0.006875 时「要 <=1% 需每格 668 次」，
    # 写成 0.00687 就变成 669（自检实测：668.0252 vs 667.54）。
    # 668.0252 是四舍五入后得到的 0.00687 的结果；真实值 0.006875 给 667.54。
    # 既然这个数字是要人去照着配 CI 的，就不能让「把 p 抄成 5 位有效数字」
    # 这种无关动作改变结论。
    n_obs, n_minor, n_total = 1600, 11, 1600
    p = float(n_minor) / n_obs
    multi = mk(2, n_total, [], "multimodal", detail=[
        {"n": n_obs - n_minor, "share": 1.0 - p, "cells": ["a"], "raw_forms": 1},
        {"n": n_minor, "share": p, "cells": ["b"], "raw_forms": 9},
    ])
    joined = " ".join(stability_miss_report(multi, 200, 8))
    say("  （实测 p = %d/%d = %.6f）" % (n_minor, n_obs, p))
    expect("独立假设 (1-p)^1600 = %.4f" % ((1 - p) ** 1600),
           "%.4f" % ((1 - p) ** 1600) in joined, True)
    expect("完全相关 (1-p)^200 = %.4f" % ((1 - p) ** 200),
           "%.4f" % ((1 - p) ** 200) in joined, True)
    expect("p 来源标成「实测次模态占比」",
           "实测次模态占比" in joined, True)
    expect("要 <=1%% 所需每格次数 = %d（独立假设，用精确 p）" % _reps_for(0.01, p),
           str(_reps_for(0.01, p)) in joined, True)
    expect("_reps_for 对精确 p 给出 668（不是把 p 抄成 0.00687 得到的 669）",
           _reps_for(0.01, p), 668)
    expect("把 p 四舍五入成 0.00687 确实会变成 669（证明上面那条不是巧合）",
           _reps_for(0.01, 0.00687), 669)

    # 2b. **没抓到**的情形：此时观测次模态比例 = 0，**不等于 p=0**，
    #     必须给 rule of three 上界而不是印一个假的 0。
    single = mk(1, n_total, [], "stable")
    j2 = " ".join(stability_miss_report(single, 200, 8))
    p_ub = 3.0 / n_total
    expect("单模态时标出 rule of three 上界", "rule of three" in j2, True)
    expect("上界 p<%.5f 对应的独立漏检 %.4f"
           % (p_ub, (1 - p_ub) ** 1600),
           "%.4f" % ((1 - p_ub) ** 1600) in j2, True)
    expect("单模态时**不**印 p=0 的 0.0000 漏检率",
           "= 0.0000" not in j2, True)
    # ⚠️ 方向性：miss=(1-p)^N 关于 p 单调**递减**，所以拿 p 的上界代进去
    #    得到的是**下界**。不标出来的话，这个数会和「668/格 = 1.0%」的
    #    定标依据看起来矛盾（其实不矛盾：那个成立于定标 p，单调性在这里
    #    指向另一个方向）。这条测试就是拦「只印数字不印方向」的回退。
    expect("rule-of-three 情形标出这是**下界**", "下界" in j2, True)
    expect("下界标注挂在现实（完全相关）那一行上",
           "[现实假设] 完全相关 (1-p)^200(每格次数) = %.4f   <- **下界**"
           % ((1 - p_ub) ** 200) in j2, True)

    # 2c. 「要 <=1% 需多少」这行，两个假设必须**不一样**：
    #     独立假设的有效样本量是总数，完全相关的只有每格次数 —— 差一个格数倍。
    #     （实测踩过：两个变量取了同一个值，于是印出「两个假设都每格 293 次」。）
    j3 = " ".join(stability_miss_report(multi, 200, 8))
    n_need = _reps_for(0.01, p)
    per_indep = int(math.ceil(n_need / 8.0))
    expect("独立假设每格 %d 次" % per_indep,
           "独立假设下只要每格>=%d 次" % per_indep in j3, True)
    expect("完全相关每格 %d 次（不是同一个数）" % n_need,
           "（**按完全相关算**）: 每格>=%d 次" % n_need in j3, True)

    # 2d. **完全相关必须印在独立前面**（2026-10-03 用户裁定）。
    #     只印对自己有利的那一列 = 又一个 38/39，所以这条要有测试守着。
    i_cor = j3.find("[现实假设] 完全相关")
    i_ind = j3.find("[乐观假设] 独立")
    expect("完全相关印在独立之前", i_cor != -1 and i_ind != -1 and i_cor < i_ind,
           True, "现实假设=%d 乐观假设=%d" % (i_cor, i_ind))
    say("")

    say("-- 2e. 默认档位必须按现实假设定 --")
    # 默认 668 是按**完全相关** <=1% 定的。若有人把它改回 200（独立假设够用的
    # 档），现实假设下误判率就是 25.2% —— 四次里有一次假红。这条测试就是拦这个的。
    p_def = STABILITY_REF_P
    expect("默认 reps = 668", STABILITY_REPS_DEFAULT, 668, "裁定 2")
    expect("默认档完全相关漏检 <= 1%%", (1 - p_def) ** STABILITY_REPS_DEFAULT <= 0.01,
           True, "= %.4f" % ((1 - p_def) ** STABILITY_REPS_DEFAULT))
    expect("默认档独立漏检 <= 1%%", (1 - p_def) ** (8 * STABILITY_REPS_DEFAULT) <= 0.01,
           True, "= %.6f" % ((1 - p_def) ** (8 * STABILITY_REPS_DEFAULT)))
    say("  （200/格在完全相关假设下是 %.4f —— 那个档已被裁定否决，"
        "改默认值会被上面这条拦住）" % ((1 - p_def) ** 200))
    say("")

    say("-- 3. 计数口径自洽 --")
    del REPORT_LINES[:]
    f, m = [], []
    add_finding(f, m, "P0", "独立问题 A", "unregistered")
    add_finding(f, m, "P0", "独立问题 B", "hash-mismatch")
    add_finding(f, m, "P0", "明细展开", "hash-mismatch-detail",
                independent=False)
    add_finding(f, m, "P1", "过期嫌疑", "stale-suspicion")
    REPORT_LINES.extend(["  [P0] 独立问题 A", "  [P0] 独立问题 B",
                         "  [P0] 明细展开", "  [P1] 过期嫌疑"])
    sm = summarize_findings(f, m)
    expect("独立 P0 数（明细不计入）", sm["independent"].get("P0", 0), 2)
    expect("独立 P1 数", sm["independent"].get("P1", 0), 1)
    expect("原始 [P0] 行数", sm["raw_p0_lines"], 3)
    expect("非独立 P0 数", sm["non_independent"].get("P0", 0), 1)
    expect("findings 与 meta 等长", len(f) == len(m), True)
    try:
        summarize_findings(f, m[:-1])
        expect("meta 长度不符时必须报错", "没报错", "报错")
    except AssertionError:
        expect("meta 长度不符时必须报错", "报错", "报错")
    del REPORT_LINES[:]

    say("")
    say("-- 4. 自述行不许含 P0/P1 方括号标记（grep 必须可对账）--")
    # 2026-10-03 实测踩过：自述里写了「报告里 [P0] 原始行数 = 40」，
    # 于是 grep -c '\[P0\]' = 42 而工具说 40 —— **同一个病从 4 缩到了 2**。
    # 任何人 grep 一次就又开一轮「到底 40 还是 42」。
    #
    # 这里**真跑一遍** verify 来查，而不是纯文本检查：纯文本检查抓不住
    # 「以后有人又加一行带标记的自述」这种回退。而它跑的是只读的 verify
    # 路径（不碰清单、不跑用例），代价与一次普通校验相同。
    say("  （子进程跑一次只读 verify，stdout 逐字检查 —— 退出码 %s）"
        % "见下")
    try:
        r = subprocess.run(
            [sys.executable, os.path.join(HERE, "verify_expected_manifest.py")],
            capture_output=True)
        out = r.stdout.decode("utf-8", "replace")
        g_p0 = out.count("[P0]")
        g_p1 = out.count("[P1]")
        m_sp0 = re.search(r"P0 原始行数 = (\d+)", out)
        m_sp1 = re.search(r"P1 原始行数 = (\d+)", out)
        expect("verify 退出码", r.returncode, 2, "子进程真跑一遍")
        expect("grep [P0] 次数 == 自述原始行数",
               (g_p0 == int(m_sp0.group(1))) if m_sp0 else "自述行没找到",
               True, "grep=%d 自述=%s"
               % (g_p0, m_sp0.group(1) if m_sp0 else "?"))
        expect("grep [P1] 次数 == 自述原始行数",
               (g_p1 == int(m_sp1.group(1))) if m_sp1 else "自述行没找到",
               True, "grep=%d 自述=%s"
               % (g_p1, m_sp1.group(1) if m_sp1 else "?"))
        expect("自洽复核行存在且无不等号",
               ("自洽复核" in out) and ("!!≠!!" not in out), True)
    except OSError as e:
        expect("真跑一遍 verify 成功", "OSError %s" % e, "跑通")
    say("")

    say("-- 5. 稳定性旋钮在真仓路径上必须**报错**，不许静默接受 --")
    # 这段验的是一个**结构性事实**：闸 2 整段只在 --update 下可达，而真仓禁止
    # --update。所以这三个旋钮在只读路径上完全无效 —— 传了却不报错，等于
    # 留一个「看起来能用、实际不动」的参数。
    # （真仓上跑 `--stability-reps 200` 实测：200 行输出里漏检概率相关字样
    #   出现 0 次，exit 2。）
    BANNER = "只在 --update 下生效"
    for flag, val in (("--stability-reps", "200"),
                      ("--stability-cells", "2"),
                      ("--stability-jobs", "4")):
        try:
            rr = subprocess.run(
                [sys.executable,
                 os.path.join(HERE, "verify_expected_manifest.py"),
                 flag, val],
                capture_output=True)
            oo = rr.stdout.decode("utf-8", "replace")
            expect("真仓路径传 %s 必须报错退出 2" % flag,
                   (rr.returncode == 2) and (BANNER in oo), True,
                   "rc=%d 横幅=%s" % (rr.returncode, BANNER in oo))
            expect("%s 的拒绝理由要说清「静默接受 = 假检验」" % flag,
                   ("静默接受" in oo) and ("--self-test" in oo), True)
        except OSError as e:
            expect("传 %s 时子进程成功" % flag, "OSError %s" % e, "跑通")
    # 不带任何旋钮时**必须**正常走完只读校验（退出码 2 = 有 P0，
    # 这是正常的，不是旋钮拒绝），否则上面那条会把所有人拦下来。
    say("  （对照：不带任何旋钮时走完只读校验，退出码 2 = 仓库有 P0，正常）")
    say("")

    say(sep)
    if fails:
        say("自检结果: **失败 %d 项** —— %s" % (len(fails), "; ".join(fails)))
        say(sep)
        return 2
    say("自检结果: 全部通过")
    say("提醒: 自检通过**不等于**判据在真实用例上够强。它只保证")
    say("        「判据不会被改成一个恒返回的东西」。真实检出能力")
    say("        由 --update 闸 2 逐例打印的漏检概率给出。")
    say(sep)
    return 0


def summarize_findings(findings, meta):
    """把 findings 折成一份**可对账**的汇总。

    返回 dict：
      raw_p0_lines      报告里实际出现的 [P0] 行数（含明细展开与行内复述）
      raw_p1_lines      同上，P1
      independent       计入总数的独立问题数（按级别分）
      by_cat            {级别: {类别: 独立条数}}
      non_independent   被刻意排除的条数（明细展开等）
    """
    from collections import Counter
    if len(findings) != len(meta):
        raise AssertionError("findings(%d) 与 meta(%d) 不等长 —— "
                             "计数口径会和明细对不上" % (len(findings), len(meta)))
    by_cat = {}
    indep = Counter()
    non_indep = Counter()
    for (lv, _msg), (cat, independent) in zip(findings, meta):
        by_cat.setdefault(lv, Counter())[cat] += 1
        (indep if independent else non_indep)[lv] += 1
    # 「原始行数」= 报告文本里 [P0] 标记出现的次数，由**打印出去的文本**数，
    # 而不是由 findings 推算 —— 否则口径一旦漂移，数字会跟着一起漂。
    raw_p0 = sum(1 for l in REPORT_LINES if "[P0]" in l)
    raw_p1 = sum(1 for l in REPORT_LINES if "[P1]" in l)
    return {"raw_p0_lines": raw_p0, "raw_p1_lines": raw_p1,
            "independent": indep, "by_cat": by_cat,
            "non_independent": non_indep,
            "total_findings": len(findings)}


# 报告文本的全局累积。`summarize_findings` 的「原始行数」是从**已打印的文本**
# 里数 [P0]/[P1] 标记得到的 —— 这样「原始行数」不可能与报告对不上。
REPORT_LINES = []


def main():
    ap = argparse.ArgumentParser(
        description="校验 test/.expected-manifest.json 与磁盘上的 .expected 是否一致"
                    "（B04 §4.3 防线 2 / 收口清单 E16）")
    ap.add_argument("--update", action="store_true",
                    help="登记**新**文件（磁盘有、清单无）。不改已登记条目，不删条目")
    ap.add_argument("--only", metavar="NAME", action="append", default=None,
                    help="配合 --update：**只**登记点名的这些，其余明确列出并跳过。"
                         "不带 --only = 登记全部未登记的（现有行为，向后兼容）。"
                         "可多次给；名字可带可不带 .expected 后缀（与 "
                         "verify_stability.py --case 同一套写法）。"
                         "点名了但文件不在磁盘、或已在清单里 = **报错并退 2**，"
                         "不静默跳过。可与 --dry-run 组合。")
    ap.add_argument("--amend", metavar="NAME", default=None,
                    help="修订一个已登记基线：先用基线 exe 复现，再追加 {from,to,at,reason}")
    ap.add_argument("--reason", default=None,
                    help="配合 --amend：为什么这次修订是对的（≥%d 字，不能是占位词）"
                         % MIN_REASON_CHARS)
    ap.add_argument("--verify-ekoc", metavar="EXE", default=None,
                    help="配合 --amend：额外把该 exe 的 sha256 记进 verified_by")
    ap.add_argument("--dry-run", action="store_true",
                    help="只打印将要发生的变更，不写盘")
    ap.add_argument("--yes", action="store_true",
                    help="配合 --update：确认「上面这份名单我审过了」。"
                         "没有它时，交互式终端会要求你手输 UPDATE，"
                         "非交互式（CI）直接拒绝执行")
    ap.add_argument("--stale-strict", action="store_true",
                    help="把「.expected 比 .eko 旧」的每一条都报成 P1 finding"
                         "（进 ci_check 的框架层问题清单，但仍不影响退出码）")
    ap.add_argument("--stale-top", type=int, default=15,
                    help="过期清单默认显示前 N 条（默认 15）")
    ap.add_argument("--reproduce-all", action="store_true",
                    help="用基线 exe 把**每一份已登记基线**实跑一遍，逐字节对比"
                         "（两个 GC 模式都跑）。这才是「基线还成不成立」的硬判据，"
                         "完全不看 mtime。慢：约 2× 全部用例，所以默认不开")
    ap.add_argument("--reproduce-retries", type=int, default=3,
                    help="**内容**失配时再重试几次，用来区分「真的坏了」和"
                         "「这个用例本身不确定」（默认 3）。"
                         "「顺序失配」不需要重试 —— 一次比较就能定性。"
                         "设 0 会让不稳定基线随机报出 P0。"
                         "**注意：这一项只在 verify 路径生效**（--reproduce-all），"
                         "`--update` 的闸 3 一次都不重试 —— 抖动检出靠闸 2 的单模态判据")
    ap.add_argument("--stability-reps", type=int, default=None,
                    help="【**仅 --update 下生效**】每个网格格重复几次"
                         "（默认 %d）。总样本数 = 格数 × 本值 = %d。"
                         "调**小**它等于放宽判据（漏检概率 (1-p)^N 上升），"
                         "所以每次运行都会把实际判据与样本数打印出来。"
                         "⚠ 不带 --update 传它会**报错退出 2** —— 因为它"
                         "在 verify 路径上完全无效，静默接受等于留一个"
                         "「看起来能用、实际不动」的旋钮"
                         % (STABILITY_REPS_DEFAULT,
                            (STABILITY_CELLS_DEFAULT or len(_vs.GRID_BASE))
                            * STABILITY_REPS_DEFAULT))
    ap.add_argument("--stability-cells", type=int, default=None,
                    help="【**仅 --update 下生效**】只取网格前 N 格"
                         "（0=全部 %d 格，默认 %d）。注意这几格走的是"
                         "结构上不同的 VM 路径（gc 两套 × VM 两套 × arena 三档）。"
                         "⚠ 不带 --update 传它会**报错退出 2**"
                         % (len(_vs.GRID_BASE), STABILITY_CELLS_DEFAULT))
    ap.add_argument("--stability-jobs", type=int, default=None,
                    help="【**仅 --update 下生效**】并发进程数（默认 %d）。"
                         "⚠ 不带 --update 传它会**报错退出 2**"
                         % STABILITY_JOBS_DEFAULT)
    ap.add_argument("--self-test", action="store_true",
                    help="跑判据的可证伪自检并退出（不碰清单、不跑用例）。"
                         "验三件事: (1) 判定函数既会通过也会拒绝，"
                         "不是恒返回通过 —— 用构造的假结果，所以与机器负载无关; "
                         "(2) 漏检概率算式 (1-p)^N 在独立/完全相关两个假设下都对; "
                         "(3) P0 计数口径自洽（明细展开不计入独立总数）。"
                         "**刻意不放进 --update 的路径**：它与真实闸 2 同量级代价，"
                         "挂在每次登记上会让成本翻倍；它本来就该在改判据后手动跑一次。"
                         "自检通过 != 判据在真实用例上够强。")
    ap.add_argument("--json", action="store_true", help="额外产出机器可读结果")
    ap.add_argument("--out", default=None, help="报告副本写入路径（UTF-8 / LF）")
    args = ap.parse_args()

    del REPORT_LINES[:]

    def say(msg=""):
        print(msg)
        REPORT_LINES.append(msg)

    if args.amend and args.update:
        sys.exit("`--update` 与 `--amend` 不能同时用：前者只登记新文件，后者只修订已登记条目。")

    # ── 稳定性闸的旋钮：没有 --update 就**报错**，不许静默接受 ──────────
    #
    # 2026-10-03 用户指出（实测）：稳定性整段（含 668 默认值、reps 覆盖告警、
    # 逐例漏检概率）全都挂在 `cmd_update` 的 `if unverified_new:` 里
    # （见「报告哪些是 P0」之后那处 if），**只在 --update 下可达**。
    # 所以在只读 verify 路径上，这三个旋钮是**完全无效**的。
    #
    # 为什么必须报错而不是接受：
    #   静默接受 = 留一个「看起来能用、实际不动」的参数。用户传了
    #   `--stability-reps 200` 却看到零效果，会得出「我试过了，没问题」——
    #   而实际上他什么都没试到。**一个不生效的参数比没有这个参数更危险**，
    #   因为它看起来被检验过了。
    #
    # ⚠ 结构事实，别再当成 bug 报一遍：**真仓上 668 这套判据不可观测。**
    #   真仓禁止跑 --update，所以 668 默认值 / reps 覆盖告警 / 逐例漏检概率
    #   在真仓上只能通过 `--self-test` 的合成结果看到。任何
    #   「668 在真仓生效过」的声明都是无源的。
    _stab_flags = [("--stability-reps", args.stability_reps),
                   ("--stability-cells", args.stability_cells),
                   ("--stability-jobs", args.stability_jobs)]
    _misused = [f for f, v in _stab_flags if v is not None]
    if _misused and not args.update:
        del REPORT_LINES[:]
        print(SEP)
        print("拒绝：%s **只在 --update 下生效**，而本次没给 --update。"
              % "、".join(_misused))
        print(SEP)
        print()
        print("这些旋钮调的是 --update 闸 2（单模态判据）的网格与样本数。")
        print("只读校验路径**根本不跑闸 2**，所以它们在这里没有任何作用。")
        print()
        print("静默接受等于留一个「看起来能用、实际不动」的参数 —— 你会")
        print("以为检验过了，其实什么都没试到。所以这里报错。")
        print()
        print("  想调判据本身  → --self-test（用构造的假结果，不跑用例）")
        print("  想真跑闸 2    → --update（会写清单；真仓上禁止）")
        print()
        print("默认值（供参考，本次未被采用）: reps=%d cells=%d jobs=%d"
              % (STABILITY_REPS_DEFAULT, STABILITY_CELLS_DEFAULT,
                 STABILITY_JOBS_DEFAULT))
        print(SEP)
        return 2
    # 补齐默认值（只有 --update 路径才会走到这里）
    if args.stability_reps is None:
        args.stability_reps = STABILITY_REPS_DEFAULT
    if args.stability_cells is None:
        args.stability_cells = STABILITY_CELLS_DEFAULT
    if args.stability_jobs is None:
        args.stability_jobs = STABILITY_JOBS_DEFAULT

    if args.self_test:
        del REPORT_LINES[:]
        return cmd_self_test(args, say)
    if args.amend:
        return cmd_amend(args, say)
    if args.update:
        return cmd_update(args, say)
    if args.reason and not args.amend:
        say("`--reason` 只在 `--amend` 下有意义，已忽略。")

    say(SEP)
    say("ekolang .expected 哈希清单校验（B04 §4.3 防线 2 / E16）")
    say(SEP)

    man, err = load_manifest()
    findings = []          # (级别, 消息) —— 形状不变，--json 消费方不受影响
    finding_meta = []      # (类别, 是否独立问题) —— 与 findings 等长

    disk = scan_expected()
    say("清单:                  %s" % disp_rel(MANIFEST))
    say("口径:                  test/*.expected 非递归（与 ci_check.py discover() 一致）")
    say("算法:                  %s over %s 归一后的字节" % (ALGORITHM, NORMALIZATION))
    say("")

    if err:
        add_finding(findings, finding_meta, "P0", err, "manifest-unreadable")
        say("框架层问题:")
        say("  [P0] %s" % err)
        say("")
        say(SEP)
        say("退出码 2 —— 框架层问题（清单不可用）")
        say(SEP)
        return 2

    reg = man["files"]
    ver = man.get("manifest_version", SCHEMA_WITHOUT_HISTORY)

    # ── 0. schema 版本 ──
    say("清单 schema:            v%d（v2 起才有 append-only 修订历史）" % ver)
    if ver < MANIFEST_VERSION:
        n_v1 = sum(1 for e in reg.values()
                   if "first_registered_sha256" not in e or "amendments" not in e)
        add_finding(findings, finding_meta, "P0",
                    "清单是 schema v%d，没有 first_registered_sha256 / amendments —— "
                    "闸 1 未生效：`--update` 仍能覆盖历史哈希（%d 条登记受影响）。"
                    "跑一次 `--update` 会把哈希未变的条目就地升级"
                    % (ver, n_v1), "schema-version")
        say("  [P0] schema v%d：%d 条登记没有修订历史，闸 1 未生效"
            % (ver, n_v1))
    else:
        say("")
    say("")

    # ── 1. 逐个重算哈希并比对 ──
    mismatched, ok = [], 0
    for name in sorted(disk):
        entry = reg.get(name)
        if entry is None:
            continue                      # 归到第 2 类
        got = disk[name][0]
        want = entry.get("sha256")
        if got == want:
            ok += 1
        else:
            mismatched.append((name, want, got, disk[name][1], disk[name][2]))
    for name, want, got, nb, rb in mismatched:
        msg = ("%s 哈希不符 —— **golden 被改动了**。清单 %s，现磁盘 %s"
               % (name, (want or "?")[:12], got[:12]))
        if rb != nb:
            msg += "（磁盘 %d 字节 / 归一后 %d 字节，差值 %d 来自 CRLF，非内容差异）" \
                   % (rb, nb, rb - nb)
        msg += "  → 修订走: --amend %s --reason \"...\"" % name
        add_finding(findings, finding_meta, "P0", msg, "hash-mismatch")

    # ── 2. 磁盘上有、清单里没有 ──
    unregistered = sorted(n for n in disk if n not in reg)
    for name in unregistered:
        add_finding(findings, finding_meta, "P0",
                    "%s 在磁盘上但不在清单里 —— 带了新基线却没登记，"
                    "清单从此漏盯它。请 --update 登记（会先过复现闸）" % name,
                    "unregistered")

    # ── 3. 清单里有、磁盘上没有 ──
    stale = sorted(n for n in reg if n not in disk)
    for name in stale:
        add_finding(findings, finding_meta, "P0",
                    "%s 在清单里但磁盘上已不存在 —— 僵尸条目，"
                    "请确认是用例被删/被改名，并 --update 同步移除" % name, "zombie")

    # ── 4. 孤儿基线 + 无 golden 用例（事实，从目录扫描）──
    all_eko, gated, no_golden, orphan = discover()
    for name in orphan:
        add_finding(findings, finding_meta, "P0",
                    "%s 没有同名 .eko —— 没有任何 runner 会比对它，"
                    "是一份永不生效的基线" % name, "orphan-baseline")

    # ── 4b. 无基线豁免核对（双向：少了红，多了也红）──
    unexempted, dead_ex, ex_problems, ex_lines = check_exemptions(no_golden, disk)
    for p in ex_problems:
        add_finding(findings, finding_meta, "P0", p, "exemption-table")
    for name in unexempted:
        add_finding(findings, finding_meta, "P0",
                    "%s 有 .eko 没有 .expected，且**不在豁免表里** —— "
                    "要么补基线（--update），要么在 %s 里写明它为什么"
                    "本来就该没有基线" % (name, disp_rel(EXEMPTIONS)), "no-golden")

    # ── 5. v2 条目不变量（闸 1 的兜底）──
    inv_bad = []
    for name in sorted(reg):
        for p in check_entry_invariants(name, reg[name]):
            inv_bad.append((name, p))
            add_finding(findings, finding_meta, "P0",
                        "%s 清单条目自相矛盾：%s" % (name, p), "entry-invariant")

    amended = sorted(n for n in reg
                     if isinstance(reg[n].get("amendments"), list) and reg[n]["amendments"])

    say("哈希比对:              %d / %d 一致" % (ok, len(disk)))
    say("不一致:                %d" % len(mismatched))
    say("未登记（磁盘有清单无）:%d" % len(unregistered))
    say("僵尸条目（清单有磁盘无）:%d" % len(stale))
    say("孤儿基线（有 .expected 无 .eko）: %d" % len(orphan))
    for ln in ex_lines:
        say(ln)
    say("无基线豁免后仍未豁免:  %d" % len(unexempted))
    say("失效豁免（该删）:      %d" % len(dead_ex))
    say("清单条目不变量被破坏:  %d" % len(inv_bad))
    say("有修订历史（amended）: %d" % len(amended))
    say("")

    # ── 只报事实、不定 P0 的那两类 ──
    if unregistered:
        say("未登记的 .expected（加了基线但没登记清单）:")
        for name in unregistered:
            say("  · %s" % name)
        say("  → 处置: python test\\verify_expected_manifest.py --update")
        say("")
    if amended:
        say("有修订历史的基线（审查时看 reason 与 first_registered_sha256）:")
        for name in amended:
            e = reg[name]
            say("  · %-34s 首次登记 %s… 修订 %d 次，最后理由: %s"
                % (name, (e.get("first_registered_sha256") or "?")[:12],
                   len(e["amendments"]), e["amendments"][-1].get("reason", "?")))
        say("")
    if mismatched:
        say("哈希不符的基线（改哈希只能走 --amend，会留 from/to/at/reason）:")
        for name, want, got, _nb, _rb in mismatched:
            say("  · %-34s 清单 %s… 磁盘 %s…" % (name, (want or "?")[:12], got[:12]))
        say("")

    say("─" * 74)
    say("以下只报事实，不影响退出码（所有权在 ci_check.py 的 no_golden）:")
    say("  .expected 总数        %d" % len(disk))
    say("  .eko 总数             %d" % len(all_eko))
    say("  有基线（进门禁）      %d" % len(gated))
    say("  有 .eko 无 .expected  %d  ← 这些从不被任何 runner 跑到" % len(no_golden))
    nogc_ng = [f for f in no_golden if f.startswith("nogc_")]
    if nogc_ng:
        say("  其中 nogc_* 无基线   %d:" % len(nogc_ng))
        for f in nogc_ng:
            say("      · %s" % f)
        say("    注: nogc_lifetime_* 把预期写在注释里却没有 .expected，")
        say("        「注释里的预期」不构成基线 —— 没有任何东西会比对它。")

    # ── 过期嫌疑（2026-10-02 新增）─────────────────────────────────────────
    #
    # 起因：`.expected` 比 `.eko` 旧的配对，此前**没有任何工具报**。清单口径
    # 只比哈希，哈希不变说明「.expected 没被改过」，但**完全看不出「.eko 改过
    # 而 .expected 没跟着重生成」** —— 于是「MATCH 是运气，不是防线」。
    #
    # ⚠ 这个信号是**工作副本局部**的，权重必须说清楚，否则会变成假警报源：
    #
    #   · git **不保存 mtime**。全新 clone 里所有文件的 mtime 都接近 checkout
    #     时刻，于是本节会报「0 个过期」，而基线照样可能是不对的。
    #   · 一次批量拷贝 / 批量 touch 会把所有 `.eko` 一起刷新，造成成片的假阳性。
    #     本仓库实测：`test_defer.expected` 落后 652 分钟，但它的 `.eko`
    #     mtime 是 09-29 10:43 —— 和一整批文件同一时刻，是批量操作的痕迹，
    #     不是「有人改了这个用例」。
    #
    # 所以它只作**分诊提示**（哪些配对值得人先看一眼），默认**不进 findings、
    # 不影响退出码**。真正硬的判据是复现闸：`--reproduce-all` 会用基线 exe
    # 把每一份已登记基线实跑一遍对比逐字节，完全不依赖 mtime。
    stale = scan_stale()
    say("  过期嫌疑（.expected 比 .eko 旧）%d / %d 配对" % (len(stale), len(gated)))
    if stale:
        say("    ⚠ 分诊提示，不是证据：git 不保存 mtime（全新 clone 会报 0 个），")
        say("      批量拷贝也会造成成片假阳性。默认不影响退出码。")
        say("      要硬的判据用 --reproduce-all；要把这条报进门禁用 --stale-strict。")
        for name, lag in stale[:args.stale_top]:
            say("      · %-42s 落后 %.1f 分钟%s"
                % (name, lag / 60.0, "  [已登记]" if name in reg else "  [未登记]"))
        if len(stale) > args.stale_top:
            say("      …… 另有 %d 个，用 --stale-top N 调整显示条数"
                % (len(stale) - args.stale_top))
        for name, _lag in stale:
            if args.stale_strict:
                add_finding(findings, finding_meta, "P1",
                            "过期嫌疑：%s 的 .expected 比 .eko 旧，"
                            "基线可能没跟着重新生成（mtime 只是提示，"
                            "用 --reproduce-all 确认）" % name, "stale-suspicion")
    say(RULE)

    # ── --reproduce-all：不看 mtime 的硬判据 ────────────────────────────────
    #
    # 上面那段 mtime 只能说「谁值得先看一眼」。这一段才是「基线还成不成立」：
    # 用基线 exe 把每份已登记基线对应的 .eko 实跑一遍，两个 GC 模式都跑，
    # 逐字节对比。**不依赖任何时间戳**，所以 clone 到哪儿结论都一样。
    #
    # 为什么默认不开：它要跑 2N 次 VM（N = 已登记基线数，本轮 89+ 量级）。
    # 慢是刻意的 —— 这不是「顺手加上」的那类检查，代价必须显式承担。
    # 实测口径与已知结果见 doc/b04-E7-align-probe.md 的「闸 2 验收」一节。
    if args.reproduce_all:
        targets = [n for n in sorted(reg) if n in disk]
        say("=" * 74)
        say("全量复现闸：对 %d 份已登记基线逐个实跑（--gc=none + --gc=mark-sweep）"
            % len(targets))
        say("  exe: %s" % disp_rel(EKO))
        say("=" * 74)
        n_ok = 0
        bad = []        # kind == content：内容真的失配 -> P0
        order = []      # kind == order  ：行集合相同、顺序不同 -> P1
        other = []      # kind == runtime/orphan：跑不起来 -> P0（查不了 ≠ 通过）
        for i, name in enumerate(targets, 1):
            ok, detail, kind = reproduce_verdict(name)
            if ok:
                n_ok += 1
            elif kind == "order":
                order.append((name, detail))
            elif kind == "content":
                # 内容失配可能是「真坏了」，也可能是**这个用例本身不确定**
                # （顺序之外的不确定性，比如时间/随机数/只差几行）。所以
                # 先按 --reproduce-retries 重试若干次再定性：
                #   重试中任何一次通过 -> 归入「不稳定」（P1）
                #   全部失败           -> 归入「确定性内容失配」（P0）
                unstable = False
                for _ in range(args.reproduce_retries):
                    ok2, _d2, _k2 = reproduce_verdict(name)
                    if ok2 or _k2 == "order":
                        unstable = True
                        break
                if unstable:
                    order.append((name, detail + "（重试 %d 次中有一次通过 → "
                                               "判定为不稳定，非确定性失配）"
                                          % args.reproduce_retries))
                else:
                    bad.append((name, detail))
            else:
                other.append((name, detail))
            if i % 20 == 0 or i == len(targets):
                say("  进度 %d/%d   通过 %d   内容失配 %d   顺序/不稳定 %d   跑不起来 %d"
                    % (i, len(targets), n_ok, len(bad), len(order), len(other)))
        say("")
        say("复现结果: %d / %d 逐字节复现" % (n_ok, len(targets)))
        for name, detail in bad:
            say("  [不通过·内容失配]   %-30s %s" % (name, detail[:96]))
        for name, detail in order:
            say("  [顺序/不稳定]      %-30s %s" % (name, detail[:96]))
        for name, detail in other:
            say("  [跑不起来]         %-30s %s" % (name, detail[:96]))
        if order:
            say("")
            say("这 %d 份基线不是「内容错了」，而是**同一输入两次跑出不同字节**"
                % len(order))
            say("（行集合相同、顺序不同 = 并发交错；重试能过 = 其它不确定性）。")
            say("  处置方向：让输出与顺序无关（例如按 worker id 排序后再打印），")
            say("  **不是**重新登记基线 —— 把某一次交错录成黄金，等于把随机性固化。")
            say("  列为 P1：它要修，但它不构成「基线被篡改」，不能和内容失配混为一谈。")
            say("  （本仓库当前已知：test_goroutine。实测不复现率 --gc=none 11/30、")
            say("    --gc=mark-sweep 12/30，是 5 个 goroutine 的完成顺序。）")
            for name, detail in order:
                add_finding(findings, finding_meta, "P1",
                            "基线不稳定：%s —— %s"
                            "处置是让输出确定，不是重新登记基线"
                            % (name, detail[:130]), "unstable-baseline")
        if bad:
            say("")
            say("这 %d 份基线在基线 exe 下**重试 %d 次仍然内容失配**。可能是："
                % (len(bad), args.reproduce_retries))
            say("  (a) 用例改过而基线没重生成（看上面 mtime 只是提示，以这里为准）")
            say("  (c) 基线 exe 已经过期，产出与现在的源码不一致")
            say("两种都不是「改基线让它对上」能解决的 —— 先分清是哪一种。")
            for name, detail in bad:
                add_finding(findings, finding_meta, "P0",
                        "基线复现失败（内容失配，重试 %d 次仍失败）："
                        "%s —— %s"
                        % (args.reproduce_retries, name, detail[:150]),
                        "reproduce-fail")
        if other:
            say("")
            say("这 %d 份基线**跑不起来**（程序失败 / 超时 / 没有同名 .eko）。"
                % len(other))
            say("  「查不了」不等于「通过」，所以仍按 P0 记。")
            for name, detail in other:
                add_finding(findings, finding_meta, "P0",
                            "基线无法判定：%s —— %s" % (name, detail[:150]),
                            "reproduce-unknown")
        say(RULE)

    for name, want, got, nb, rb in mismatched:
        # 【非独立】这是上面 hash-mismatch 那条的展开明细。
        # 刻意**不**计入独立问题数：一条哈希不符在报告里出现两行，
        # 是排版需要，不是两个问题。这正是上一轮「38 vs 39」的来源。
        add_finding(findings, finding_meta, "P0",
                    "明细 %s: 清单 %s ≠ 现磁盘 %s"
                    % (name, (want or "?")[:16], got[:16]),
                    "hash-mismatch-detail", independent=False)

    say(RULE)
    # ── C′：不可验证的 provenance —— 被校验命中时必须喊 ──────────────
    prov_hits = []
    for name in sorted(reg):
        w = (provenance_warning(name, reg[name], disk)
             or _provenance_warning_v1_view(name, reg[name], disk))
        if w:
            prov_hits.append((name, w))
    if prov_hits:
        say("⚠ 有 %d 条登记的「首次登记值」不可验证（C′）" % len(prov_hits))
        say(RULE)
        for name, w in prov_hits:
            for ln in w:
                say("  " + ln)
            say("")
        say("  为什么这值得单独喊：v1 没有修订记录，所以从 v1 回填出来的")
        say("  「首次登记值」既可能是真的首次值、也可能是 v1 期间被 --update")
        say("  覆盖后的值，从清单里**无法区分**。而 amendments[0].from 又以它")
        say("  为起点 —— 不标出来，就会有一整条修订链建在一个没人证过的值上。")
        say(RULE)
        for name, _w in prov_hits:
            add_finding(findings, finding_meta, "P1",
                        "首次登记值不可验证（无独立证人，C′）：%s —— "
                        "git 里该文件只有一个 blob 且等于当前值，"
                        "清单旧值从未进过任何提交；amendments[0].from 以它为起点"
                        % name, "provenance-unverified")
    say(RULE)
    if findings:
        say("框架层问题 (%d 条记录)" % len(findings))
        say(RULE)
        for lv, msg in findings:
            say("  [%s] %s" % (lv, msg))
    else:
        say("框架层问题: 无")
    say("")

    # ── 汇总（2026-10-03 新增）：总数由**本脚本**给出 ──────────────────
    #
    # 之前这里只打印每一条、从不打印总数，于是「P0 有几个」只能靠人把 [P0]
    # 行数一遍 —— 两条线分别报 38 和 39，两个都是人拼的。
    # 裸数字正是下一次两条线拼出两个数的原料，所以连**计数规则**一起印。
    sm = summarize_findings(findings, finding_meta)
    ind = sm["independent"]
    ind_p0 = ind.get("P0", 0)
    ind_p1 = ind.get("P1", 0)

    say("=" * 74)
    say("问题总数（本脚本统计，不靠人数行）")
    say("=" * 74)
    # ⚠️ 下面这几行**绝对不许**再出现 P0/P1 那个方括号标记 —— 2026-10-03 实测踩过：
    #    自述里写了「报告里 [P0] 原始行数 = 40」，于是
    #        grep -c '\[P0\]' = 42   （40 条真问题 + 自述自己那 2 行）
    #    工具说 40、人 grep 得 42 —— **这就是 38/39/40/42 之争的同一个病**，
    #    只是从 4 缩到了 2。换个人 grep 一次就又开一轮。
    #    判据：任何人 grep 这个 token，必须得到与这里自述**完全相同**的数。
    #    所以自述里一律写成「P0 原始行数 = 40」这种不带方括号的写法。
    say("  独立问题  P0 = %d    P1 = %d" % (ind_p0, ind_p1))
    say("  P0 原始行数 = %-4d （报告里每条问题前的方括号标记共出现这么多次；"
        "含明细展开与行内复述，所以 != 独立问题数 %d）"
        % (sm["raw_p0_lines"], ind_p0))
    if sm["raw_p1_lines"]:
        say("  P1 原始行数 = %-4d （同上口径）" % sm["raw_p1_lines"])
    say("  对账: 独立 %d + 非独立 %d + 行内复述 %d = 原始 %d"
        % (ind_p0, sm["non_independent"].get("P0", 0),
           sm["raw_p0_lines"] - ind_p0 - sm["non_independent"].get("P0", 0),
           sm["raw_p0_lines"]))
    say("")
    say("  计数规则（**哪几类算独立问题**，逐类列出）:")
    for lv in sorted(sm["by_cat"]):
        for cat in sorted(sm["by_cat"][lv]):
            doc = FINDING_CAT_DOC.get(cat, "（未登记类别 —— 计数口径有缺口）")
            is_ind = not cat.startswith("hash-mismatch-detail")
            # 口径是「该类别是否独立」，不是逐条看 —— 同一类别里不会混着独立与非独立
            say("    [%s] %-3s %-24s x%-3d %s"
                % ("独立  " if is_ind else "非独立", lv, cat,
                   sm["by_cat"][lv][cat], doc))
    say("")
    say("  退出码 → 独立问题数 的对应关系:")
    say("    0  = 独立 P0 为 0（无论 P1 有几条；P1 不影响退出码）")
    say("    2  = 独立 P0 >= 1")
    say("    （其它退出码各有独立含义，不在本表：--amend 拒绝=2、"
        "--update 拒绝=2、argparse 用法错=2）")
    say("=" * 74)
    say("")

    hard = ind_p0 > 0
    code = 2 if hard else 0
    say(SEP)
    say("退出码 %d —— %s" % (code, {0: "全部一致", 2: "框架层问题（golden 清单不自洽）"}[code]))
    say("退出码 %d 对应独立 P0 = %d" % (code, ind_p0))
    say(SEP)

    # ── 自洽复核：落定后再数一遍标记，证明「任何人 grep 都得到同一个数」──
    #
    # 上面那个「原始行数」是在打印**之前**数的（它必须在那之前数，否则自述
    # 本身会把自己算进去）。这一处在**全部**报告文本定稿后重新数一遍，
    # 两个数必须相等。不相等就说明自述段里混进了带标记的文字 —— 也就是
    # 2026-10-03 踩过的那个「工具说 40、人 grep 得 42」。这条把它变成
    # **可被机器抓住的失败**而不是「谁记得这个约定」。
    #
    # 注意它**不改变退出码**：它判的是本脚本自己的 bug，不是仓库的账，
    # 混进 P0 判定会让「仓库有问题」和「门禁写错了」两种退出码撞在一起。
    recheck_p0 = sum(1 for l in REPORT_LINES if "[P0]" in l)
    recheck_p1 = sum(1 for l in REPORT_LINES if "[P1]" in l)
    ok_p0 = (recheck_p0 == sm["raw_p0_lines"])
    ok_p1 = (recheck_p1 == sm["raw_p1_lines"])
    say("自洽复核: 全报告文本里 P0 标记出现 %d 次 %s 自述的 %d; "
        "P1 标记出现 %d 次 %s 自述的 %d"
        % (recheck_p0, "==" if ok_p0 else "!!≠!!",
           sm["raw_p0_lines"], recheck_p1, "==" if ok_p1 else "!!≠!!",
           sm["raw_p1_lines"]))
    say("  （任何人 grep 这个 token 都必须得到上面那组数。"
        "不等就是本脚本的 bug —— 自述里混进了带标记的文字。）")
    if not (ok_p0 and ok_p1):
        print("!! 本脚本自述的行数与报告实际内容不符 —— 这是门禁自身的 bug，"
              "不是仓库的问题。不影响退出码（那会与仓库问题的退出码撞车），"
              "但请修本脚本。", file=sys.stderr)
    say("")

    if args.out:
        try:
            d = os.path.dirname(os.path.abspath(args.out))
            os.makedirs(d, exist_ok=True)
            with open(args.out, "w", encoding="utf-8", newline="\n") as f:
                f.write("\n".join(REPORT_LINES) + "\n")
            say("权威副本: %s" % args.out)
        except OSError as e:
            print("（报告副本写入失败：%s）" % e, file=sys.stderr)

    if args.json:
        try:
            p = (os.path.splitext(args.out)[0] + ".json") if args.out \
                else os.path.join(ROOT, "build", "agent-ci", "expected-manifest.json")
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, "w", encoding="utf-8", newline="\n") as f:
                json.dump({
                    "findings": findings,
                    # 计数口径也进 JSON：机器消费方不许再自己数行。
                    "finding_meta": [{"cat": c, "independent": i}
                                     for c, i in finding_meta],
                    "summary": {
                        "independent_p0": sm["independent"].get("P0", 0),
                        "independent_p1": sm["independent"].get("P1", 0),
                        "raw_p0_lines": sm["raw_p0_lines"],
                        "raw_p1_lines": sm["raw_p1_lines"],
                        "non_independent_p0":
                            sm["non_independent"].get("P0", 0),
                        "by_cat": {lv: dict(sm["by_cat"][lv])
                                   for lv in sm["by_cat"]},
                        "counting_rule":
                            "独立问题 = 类别非 hash-mismatch-detail 的 finding 条数;"
                            "原始行数 = 报告文本中 [P0] 标记出现次数(含明细展开与行内复述)",
                    },
                    "exit": code,
                    "expected_total": len(disk),
                    "hash_ok": ok,
                    "mismatched": [m[0] for m in mismatched],
                    "unregistered": unregistered,
                    "stale": stale,
                    "orphan": orphan,
                    "invariant_broken": [n for n, _ in inv_bad],
                    "amended": amended,
                    "no_golden": no_golden,
                    "gated": gated,
                    "schema_version": ver,
                }, f, ensure_ascii=False, indent=2)
            say("机器可读: %s" % p)
        except OSError as e:
            print("（JSON 写入失败：%s）" % e, file=sys.stderr)

    return code


if __name__ == "__main__":
    sys.exit(main())