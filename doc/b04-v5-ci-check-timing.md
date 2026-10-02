# V5 —— `ci_check.py` 全量耗时与 `--quick` 行为

> **性质:只读调查。未修改 `tools/ci_check.py`,未修改任何 `.eko` / `.expected`,
> 未执行任何 git 写操作,未运行 `build.bat`。**
> 全部数字为 2026-10-01 本机实测,每条附命令与原始输出。
>
> 编写方:V5 线
> 被测二进制:`build\baseline\ekoc.exe`(全程固定副本)

---

## §0 结论(一句话)

**`--quick` 不是慢也不是卡 —— 它在复用差分报告时 3.2 秒跑完,在没有可复用报告时
要 220~237 秒,因为它照样跑了完整的 `diff_backends`(95 个用例 × 每个一次 g++ 编译)。**
原批次 300 秒超时的原因是「冷启动」路径,不是死循环、不是等输入、不是等锁。

顺带查出一个更要紧的问题:**全量门禁在没有可复用报告时永远走不到交叉归因阶段**,
在 `ci_check.py:733` 提前 `return 2`(详见 §5)。

---

## §1 测量环境与基线校验

### §1.1 被测二进制

| 项 | 值 |
|---|---|
| 路径 | `D:\project\litematica-preview\ekolang\build\baseline\ekoc.exe` |
| sha256 | `1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79` |
| 大小 | 1333206 字节 |

**跑前跑后校验(每一轮测量都各自校验,全部一致):**

```
$ (Get-FileHash build\baseline\ekoc.exe -Algorithm SHA256).Hash.ToLower()
1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79     # 起测前
...
1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79     # 五轮测完后
```

`interpreter\ekoc.exe` 全程未被本线触碰(实测 sha256 同上值)。

### §1.2 源码新鲜度:新鲜

```
$ $env:EKO_BIN='...\build\baseline\ekoc.exe'
$ python tools\check_build_freshness.py --json
{
  "exe": "build/baseline/ekoc.exe",
  "exe_sha256": "1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79",
  "newest_source": { "path": "interpreter/backends/NativeBackend.hpp" },
  "reason": "exe 不比任何源文件旧",
  "source_count": 48,
  "stale_count": 0,
  "status": "fresh"
}
```

→ 门禁的「陈旧 P0」没有触发,**这轮耗时数字测的是当前源码的编译产物**。

### §1.3 ⚠ 必须踩的一个坑:`g++` 不在 PATH 上,门禁会**假快**

这一条不是推测,是本轮实际踩到并定位的。

`ekoc` 的 native 后端是**外呼编译器**的,不是内建:

```
interpreter/main.cpp:505
    std::string cmd = "g++ -std=c++17 -O2 -Iinterpreter/backends -o \"" ...
interpreter/main.cpp:508
    int rc = std::system(cmd.c_str());
```

`std::system` 走 `cmd.exe`,`cmd.exe` 只按 **PATH** 找 `g++`,**不看 exe 同目录**。
所以管理者补到 `build\baseline\` 的那三个 MinGW DLL 只解决了「ekoc 自己能启动」,
**没有解决「ekoc 找得到 g++」**。两件事必须分开验证:

```
# A) ekoc 自己能不能跑(只看 DLL,与 PATH 无关)—— 实测通过
$env:PATH='C:\Windows\system32;C:\Windows'
$ build\baseline\ekoc.exe --version
ekoc 0.1.0
  ekoc --version rc=0

# B) native 后端能不能跑(取决于 PATH 上有没有 g++)—— 实测失败
$env:PATH='C:\Windows\system32;C:\Windows'
$ build\baseline\ekoc.exe --target=native --artifacts <tmp> test\test_closure.eko
'g++' 不是内部或外部命令，也不是可运行的程序或批处理文件。
  native rc=1   native.exe produced=0
```

**这个坑的杀伤力在于它让测量结论反向:**

| PATH 上有 g++ | `diff_backends` 耗时(95 例) | 门禁表现 |
|---|---|---|
| **无**(本轮第一次误测) | **3.0 秒**(每例 g++ 秒失败) | `--quick` 看起来「3 秒搞定」,是假的 |
| **有**(g++ 16.2.0) | **216.7 ~ 234.5 秒** | 真实耗时 |

所以本报告所有耗时数字都是 **PATH 置了 mingw64** 的结果,每轮测量脚本第一行都打印
`PATH_patched=True  gpp=g++.exe (MinGW-W64 ...) 16.2.0` 作为凭证。

> **建议 B04 后续所有涉及 native 的测量都照办。** 只跑 VM 时 PATH 无关。

---

## §2 核心实测数据

### §2.1 四组测量总表

全部 `cwd = D:\project\litematica-preview\ekolang`,`EKO_BIN` 指向基线副本。

| 编号 | 命令 | 墙钟耗时 | ci_check 自报子步骤 | 进程退出码 |
|---|---|---|---|---|
| **M1** | `python tools\ci_check.py --quick --no-reuse-diff` | **237.2 s** | `run_all (vm)` exit=0 **2.5 s**<br>`diff_backends` exit=1 **234.5 s** | 2(代码路径 `:731`,该轮未捕获) |
| **M2** | `python tools\ci_check.py --quick` | **3.2 s** | `run_all (vm)` exit=0 **3.0 s**<br>差分**复用**(无 diff 步骤行) | **2(实测捕获)** |
| **M3** | `python tools\ci_check.py --no-reuse-diff` | **458.1 s** | `run_all (both)` exit=1 **230.1 s**<br>`diff_backends` exit=1 **227.9 s** | 2(代码路径 `:739`,该轮未捕获) |
| **M4** | `python tools\ci_check.py` | **222.1 s** | `run_all (both)` exit=1 **221.8 s**<br>差分**复用**(无 diff 步骤行) | **2(实测捕获)** |
| **R1** | `python tools\ci_check.py --quick --no-reuse-diff`(M1 重复样本) | **220.1 s** | `run_all (vm)` exit=0 **3.3 s**<br>`diff_backends` exit=1 **216.7 s** | 2(代码路径 `:731`) |

**原始输出摘录(M1 / M3 / M4 的前两行,`·` 行由 ci_check 自己打印):**

```
M1:   · run_all (vm)           exit=0  用时 2.5s
      · diff_backends          exit=1  用时 234.5s

R1:   · run_all (vm)           exit=0  用时 3.3s
      · diff_backends          exit=1  用时 216.7s

M3:   · run_all (both)         exit=1  用时 230.1s
      · diff_backends          exit=1  用时 227.9s

M4:   · run_all (both)         exit=1  用时 221.8s
      (只有一行 —— diff_backends 整步被跳过,报告复用了旧文件)
```

### §2.2 直接回答 Q1:`--quick` 要多久,停在哪一步

| 场景 | 耗时 | 停在 / 干了什么 |
|---|---|---|
| **有可复用差分报告** | **3.2 s**(≈3.0 s 全花在 `run_all --target vm`) | 只跑 VM,与文档字符串宣称的「≈3s」一致 |
| **无可复用差分报告** | **220.1 ~ 237.2 s** | `run_all --target vm` 约 3 秒,**然后跑完整 `diff_backends` 216~235 秒** |

> **原批次 300 秒超时的落点:第 2 个子命令 `test\diff_backends.py`。**
> 第 1 个子命令 `run_all_expected.py --target vm` 实测只要 2.5~3.3 秒,
> 不可能是它。剩下的 216~235 秒全在差分上。

### §2.3 直接回答 Q2:是慢,不是卡

四条独立证据:

**证据 1 —— 进度线性增长,无平台期。** 在 M1 运行期间用外部探针数
`build\agent-diff\artifacts\*.gen.cpp`(每例一个,随进度增加):

```
t ≈ +95 s   gen.cpp = 37   (共 95 例)
t ≈ +245 s  gen.cpp = 90
```

37 → 90 均匀推进,速率约 0.37 例/秒。**死循环或卡死不会出现这种线性增长。**

**证据 2 —— 进程树实拍(慢在干活,不是在等)。** 在 R1 运行到 45~70 秒时取快照:

```
ci_check pid=36676  cmd="python.exe" tools\ci_check.py --quick --no-reuse-diff
  python.exe  pid=9988   python.exe test\diff_backends.py          ← 元凶子命令
    ekoc.exe  pid=25224  build\baseline\ekoc.exe --no-cache --target=native --artifacts ...
      cmd.exe pid=14488  cmd.exe /c g++ -std=c++17 -O2 -Iinterpreter/backends -o "..."
        g++.exe pid=35444  g++ ... -o "...test_factory.native.exe" ...   ← 在编译
```

另一时刻(同一轮,25 秒前)拍到的是:

```
    ekoc.exe  pid=28680
      cmd.exe pid=1972
        test_escape_rec.native.exe pid=8724                        ← 上一例编完了,在跑
```

两次快照的进程**不同**(g++ 编 `test_factory` vs `test_escape_rec` 的 exe 在跑),
说明它在一例一例往前推。

**没有等锁、没有等输入、没有自旋。** 树上只有一个 `cmd.exe`,没有排队等待,
`g++.exe` 是实打实在编译。

**证据 3 —— 单例成本与整轮成本自洽。**

```
$ 单独跑一次 native 编译:
  test_closure  native rc=0 elapsed=2.41s

$ 整轮折算:
  diff_backends  216.7 s / 95 例 = 2.28 s/例
  diff_backends  227.9 s / 95 例 = 2.40 s/例
  run_all(both)  221.8 s / 89 例 = 2.49 s/例
```

三个独立来源都落在 **2.3~2.5 s/例**,和单例实测的 2.41 s 吻合。
95 × 2.4 s ≈ 228 s,与实测 216~235 s 吻合。**账算得平,没有隐藏的等待。**

**证据 4 —— 没有一次测量真的触发超时。** 全部五轮都在超时前自然结束
(`FINISHED_WITHIN_TIMEOUT=True`),所以不存在「需要 kill 才能结束」的情形。

### §2.4 直接回答 Q3:卡在哪个子命令,有没有子进程挂死

**没有挂死。** 唯一吃时间的子命令是 `test\diff_backends.py`
(`diff_backends.py:622` 的 `run_script(DIFF_BK, db_args, timeout=7200, ...)`),
它串行地对 95 个 `test_*.eko` 各跑一次 VM + 一次 native,而每次 native = 一次
`g++ -std=c++17 -O2` 全量编译(实测 2.4 s,占 99% 的墙钟)。

给它 7200 秒的超时是合理的余量(实测只用了 216~235 秒),**不构成卡死风险**。

### §2.5 直接回答 Q4:全量要多久

| 场景 | 耗时 | 构成 |
|---|---|---|
| 复用差分报告 | **222.1 s** | 只有 `run_all --target both` |
| 无可复用报告 | **458.1 s** | `run_all --target both` 230.1 s + `diff_backends` 227.9 s |

**全量 ≈ 3.7 分钟(复用)/ 7.6 分钟(冷)**,与 `ci_check.py:59` 文档字符串宣称的
「run_all both ≈4min + 差分 ≈6min」量级一致(实测差分比它估的快,约 3.8 min 而非 6 min)。

### §2.6 直接回答 Q5:实际退出码与 `no_golden`

| 项 | 实测值 |
|---|---|
| `--quick` 退出码 | **2**(`PROCESS_EXIT=2`,实测捕获) |
| 全量退出码 | **2**(`PROCESS_EXIT=2`,实测捕获) |
| `--strict` | 未测(改动仅在 P1 存在时把 2 提前,当前已是 2,无观测价值) |

**`no_golden` 实测:不是恒定的 42,测量期间在 42 / 43 / 44 之间漂移。**

| 时间(UTC) | 来源 | `no_golden` | gated |
|---|---|---|---|
| 06:03:05 | 本线首次目录扫描 | **42** | 76 |
| 06:10:40 | M1 报告内 | **43** | 76 |
| 06:11:30 | 本线目录扫描 | **42** | 83 |
| 06:19:47 | M3 报告内 | **42** | 83 |
| 06:21:43 | M2 报告内 | **42** | 89 |
| 06:27:00 | 本线目录扫描 | **44** | 93 |
| 06:31:10 | R1 报告内 | **44** | 93 |

> **§0.2 的「实测当前 no_golden = 42」在今天仍然成立,但它已经是一个移动靶。**
> 派单里 §0.1「门禁数字是移动靶」的教训在本轮被再次证实,只是这次移动的是
> `no_golden` 本身。**任何把 42 写进文档当常量的地方,现在就该改成扫描。**

**为什么退出码恒为 2(代码分析,非实测推算,但与实测一致):**

```python
# ci_check.py:856-858
hard = any(lv == "P0" for lv, _ in findings)
if hard or no_golden:
    code = 2
```

只要 `no_golden` 非空就必然 2。当前 `no_golden = 44`,所以**门禁在补齐
这 44 份 `.expected` 之前不可能返回 0**。

`--quick` 更直接 —— `ci_check.py:710-731` 无条件 `return 2`,连 `hard` 都不看:

```python
say("退出码 2 —— --quick 不是完整门禁，不能用于判定「全绿」")
...
return 2
```

即 **`--quick` 的退出码 2 是设计如此,不是缺陷,不能用它判断语料健康度。**

---

## §3 根因:`--quick` 为什么会跑 234 秒

代码在 `ci_check.py:594-623`。逐行看:

```python
594    # ── diff_backends.py（能复用就复用）──
596    diff = None
597    diff_err = None
598    if args.quick:
599        diff_err = "--quick 模式不跑差分（native 每例约 3.4s，全量约 4min）"
600    diff_expected = len(diff_scope) if not args.only else None
601    if not args.no_reuse_diff and os.path.exists(DIFF_REPORT):
602        cand, cerr = parse_diff_report(DIFF_REPORT)
603        ...                                    # ← 复用分支
619            diff_err = (...)
620    if diff is None:
621        db_args = [] if not args.only else ["--only", args.only]
622        code, db_out, db_err = run_script(DIFF_BK, db_args, timeout=7200,
623                                          label="diff_backends")     # ← 照样跑
```

**`:598` 只是给 `diff_err` 赋了一句文案,没有任何控制流阻止 `:620-623`。**
所以 `--quick` 在「没有可复用报告」时**必然**落到 `:620`,跑完整差分。

而 `--quick` 自己的报告却在 `:716` 打印:

```
VM-native 逐例比对:     未验证（--quick）
⚠ --quick 只有 VM 一根轴。native 未跑、差分未跑，
```

> **门禁的输出和门禁自己刚做过的事互相矛盾。**
> `--quick --no-reuse-diff` 的报告里写着「差分未跑」,而同一次运行的第 2 行
> 写着 `· diff_backends exit=1 用时 234.5s`。这是本轮最容易误导人的地方 ——
> 一个读者只看报告正文会以为 `--quick` 没碰 native。

**触发「跑差分」的三个条件(任一成立就跑):**

| 条件 | 实测是否满足 |
|---|---|
| `build\agent-diff\artifacts\diff_backends_report.txt` 不存在 | **本轮起点就是这种状态**(实测 `Test-Path` = False) |
| 报告文件 mtime 早于 `ekoc` 的 mtime(刚重编过) | 任何人跑一次 `build.bat` 就会触发 |
| 报告表格行解析不出 / 汇总数与行数不符 | 报告被截断时触发 |

原批次测到 300 秒超时,几乎必然是落在第一条(报告文件不存在)。**这不是某个人的
环境问题,是「刚 clone 下来 / 刚重编过」时的默认路径。**

---

## §4 附带查到的第二个问题:全量门禁走不到交叉归因

M3(冷路径全量)的报告里,**逐例归因整段被跳过**:

```
VM:                    <空>          ← 注意:这一行后面什么都没有
差分:                  无有效数据
...
  [P0] 差分数据缺失：差分输出只解析出 95 个用例，预期 75 —— 进度行格式可能已变，本脚本已拒绝猜测
```

原因是一个**结构性算术错误**,与本任务无关但必须记录:

```python
# ci_check.py:599   —— 期望值按「有基线 ∧ test_ 前缀」算
diff_expected = len(diff_scope)

# ci_check.py:365-367 —— 严格相等才接受
if expected_n is not None and len(rows) != expected_n:
    return None, ("差分输出只解析出 %d 个用例，预期 %d ...")
```

而实际跑的用例是:

```python
# diff_backends.py:290-291 —— 按「test_ 前缀」扫,完全不看有没有 .expected
cases = sorted(f for f in os.listdir(HERE)
               if f.startswith("test_") and f.endswith(".eko"))
```

**本线目录扫描实测:**

```
test_*.eko 总数                = 95   ← diff_backends 实际跑这么多
test_*.eko 其中有基线的        = 75   ← ci_check 期望这么多
test_*.eko 其中没有基线的      = 20   ← 永久缺口
→ 75 + 20 = 95,期望值永远对不上
```

那 20 个是:`test_ast` / `test_ast2` / `test_bad` / `test_bad_bare` /
`test_closure` / `test_colon_assign` / `test_defer_min` / `test_go_features` /
`test_int` / `test_int_str` / `test_int_val` / `test_int2` / `test_ir_basic` /
`test_ir_func` / `test_net_concurrent` / `test_range_simple` / `test_range2` /
`test_short_decl` / `test_simple_add` / `test_var`。

**后果:全量门禁的行为是不确定的,取决于磁盘上恰好有没有一个旧报告文件。**

| 路径 | 差分来源 | 是否到达交叉归因 |
|---|---|---|
| 冷(无报告) | 实跑 95 例 → 解析失败 | **否**,`ci_check.py:733` 提前 `return 2` |
| 热(有报告) | 复用,不校验数量 | **是**(M4 实测给出 PASS/FORK/NOT_CORROBORATED 完整归因) |

M4(复用路径)实测确实走完了归因:

```
VM:                    89/89 通过
native:                85/89 通过  （未构建 1：PARSE-GAP/COMPILE-FAIL）
VM-native 逐例比对:     一致 72 | 分叉 4 | 两侧同错 0 | 不一致 0
逐例分类:              FORK=4  NOT_CORROBORATED=13  PASS=72
可信通过:              49 例带独立依据（L1/L2）＋ 23 例仅自证（L3/未分级）
```

**同一个命令,有没有旧报告文件,决定它报的是「17 个用例要人看」还是「无有效数据」。**
这比耗时问题严重 —— 耗时只是慢,这个是门禁结论会因磁盘状态而变。

---

## §5 用例数是移动靶(本轮再次证实)

派单要求「用例数从目录扫描得出,不写死常量」。以下是本线三次独立目录扫描
(全部用 `ci_check.py:148-162 discover()` 的同口径:有同名 `.expected` 才算有基线):

```
# 06:03:05Z
all_eko = 118   有基线 = 76    无基线 = 42    孤儿基线 = 0

# 06:11:30Z
all_eko = 125   有基线 = 83    无基线 = 42    孤儿基线 = 0

# 06:27:00Z
all_eko = 137   有基线 = 93    无基线 = 44    孤儿基线 = 0
```

**24 分钟内 `.eko` 从 118 涨到 137,有基线从 76 涨到 93。**

不过有一个对测量有利的巧合:

```
gated 且 test_ 前缀 = 75    ← 全程稳定（M1/M2/M3/M4 四轮都是 75）
全部 test_ 前缀     = 95    ← 全程稳定
```

**新增的全是 `nogc_` 前缀(B04 线在加无 GC 用例),而 `nogc_` 不匹配
`test_` 前缀,所以进不了 `diff_backends`。**

因此:

- **`diff_backends` 的耗时(约 220~235 s)在这几轮里是稳定的、可比的。**
- **`run_all --target both` 的耗时随有基线用例数线性增长**(76 例时不在本轮测量范围内;
  83 例 230.1 s;89 例 221.8 s)。**再往上涨,全量门禁会等比变慢。**

> 这条要转给 B04:**每加一个带 `.expected` 的 `nogc_` 用例,全量门禁就多付
> 约 2.4 秒**(`run_all --target both` 会对每个有基线用例做一次 native 编译)。
> 39 例的套件全加完,约多 95 秒。**这不是反对加用例,是要求把「全量 ≈ 458 s」
> 这个数字标注成「当前 93 例时的值」。**

---

## §6 建议(**我没有改 `ci_check.py`,以下全部是建议,待 B4.5 独占窗口时处理**)

按性价比排序。**前两条各只需改 1~3 行,却能把「不确定」变成「确定」。**

### 建议 1(最高优先级):让 `--quick` 真的不跑差分

现在 `:598` 只赋文案不拦控制流。最小改动:

```python
# ci_check.py:620
if diff is None:
    if args.quick:                       # ← 加这两行
        pass                             #   quick 模式不补跑差分
    else:
        db_args = ...
```

或者更保守:在 `:598` 设一个 `allow_diff_run = not args.quick`,`:620` 判它。

**收益:`--quick` 的耗时从「不确定的 3.2 s 或 230 s」变成「恒定 3.2 s」。**
这正是文档字符串 `:60` 已经承诺、但代码没兑现的东西。

### 建议 2(顺手,1 行):修 `:716` 那句自相矛盾的话

即使不改建议 1,也应把

```python
say("⚠ --quick 只有 VM 一根轴。native 未跑、差分未跑，")
```

改成如实反映**本轮是否真的跑了差分**,例如:

```python
say("⚠ --quick 只有 VM 一根轴。差分%s。" %
    ("本轮未跑" if args.quick and diff is None else "本轮跑了，但结论未采信"))
```

**理由:一份写着「差分未跑」的报告,和同一份报告第 2 行写着
`diff_backends 用时 234.5s` 放在一起,读者只能二选一地相信。这是本轮最容易
让人误判「我刚才是不是白跑了 4 分钟」的地方。**

### 建议 3:让 `--quick` 在**冷路径**下也给出确定语义

现状是「有旧报告 → 3.2 s,无旧报告 → 230 s」。同一个开关两种成本,
使用者无法预期。建议 `--quick` 在无旧报告时**明确拒绝并说明**:

```
--quick 需要一份可复用的差分报告,但它不存在(首次运行 / 重编后必然如此)。
要跑全量请去掉 --quick,或先跑一次 test\diff_backends.py(约 4 分钟)。
```

**理由:一个开关有两种耗时模式时,人只会记住慢的那个,于是干脆不用 `--quick`。**

### 建议 4:修 `diff_expected` 的算术(§4 的根因)

让 `diff_backends` 与 `ci_check` 用同一个口径。要么
`diff_backends.py:290` 也加上「有基线」过滤,要么 `ci_check.py:599`
改用 `test_` 前缀总数。**前提是 B04 线补齐那 20 份 `.expected`**,
否则差分覆盖面会缩小。

> ⚠ 注意:这条会**减少**差分工具跑的用例数(95 → 75),与 §0.2 的
> 「不要让有基线的用例逃出覆盖」方向相反。**必须先和 B04 线对齐再动。**
> 本线不提方案,只登记问题。

### 建议 5:文档里的耗时数字全部改成「条件 + 时点」格式

`ci_check.py:59-60` 现在写的是:

```
python tools\ci_check.py                # 全量（run_all both ≈4min + 差分 ≈6min）
python tools\ci_check.py --quick        # 只跑 VM（≈3s），native/差分标「未运行」
```

建议改成实测值 + 条件:

```
python tools\ci_check.py                       # 全量 222s(有可复用差分报告) / 458s(无)
python tools\ci_check.py --no-reuse-diff       # 强制重跑差分
python tools\ci_check.py --quick               # 3.2s,但仅当差分报告可复用;
                                              # 否则 220~237s(现状缺陷,见建议 1)
```

### 建议 6(不在本线授权范围,但要记):`run_all` 不报 ekoc 指纹

`ci_check.py:459-473` 已把它列为 P1,实测复现:全量报告里稳定出现
`[P1] **run_all_expected.py 不报 ekoc 指纹**`。本次调查用 `EKO_BIN` + 前后
sha256 校验把这个盲区绕过去了,**根治要改 `run_all_expected.py`**,
而那在本线禁令内。本线只登记。

---

## §7 复现命令

```powershell
cd D:\project\litematica-preview\ekolang
$env:EKO_BIN = 'D:\project\litematica-preview\ekolang\build\baseline\ekoc.exe'
$env:PATH = 'C:\Environment\cpp\mingw64\bin;' + $env:PATH   # native 必需,见 §1.3

# 校验基线 exe
(Get-FileHash $env:EKO_BIN -Algorithm SHA256).Hash.ToLower()
# 期望 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79

# 冷路径 --quick(约 230 秒)—— 这是「300 秒超时」的那个
python tools\ci_check.py --quick --no-reuse-diff

# 热路径 --quick(约 3 秒)
python tools\ci_check.py --quick

# 全量 冷 / 热
python tools\ci_check.py --no-reuse-diff
python tools\ci_check.py

# 退出码
python tools\ci_check.py --quick ; $LASTEXITCODE      # -> 2

# 目录扫描口径的用例数(不要引用文档里的常数)
$all=@(Get-ChildItem test -Filter *.eko -File)
$exp=@(Get-ChildItem test -Filter *.expected -File | ForEach-Object {$_.Name})
$gated=@($all | Where-Object { $exp -contains ($_.BaseName + '.expected') })
"all=$($all.Count)  gated=$($gated.Count)  no_golden=$($all.Count - $gated.Count)"
```

超时保护用 `Start-Process` + `Wait-Process -Timeout`,超时时
`taskkill /T /F /PID <pid>` 杀整个进程树(只 kill 父进程会留下
`g++.exe` / `*.native.exe` 孤儿)。测量脚本放在
`C:\Users\Public\tmp\opencode\v5\`,**未进仓库**。

---

## §8 纪律声明

| 项 | 状态 |
|---|---|
| 修改 `tools/ci_check.py` | **没有**(只读调查) |
| 修改 `test/run_all_expected.py` | 没有 |
| 修改任何 `interpreter/**` 源文件 | 没有 |
| 修改 / 新建任何 `.eko` / `.expected` | 没有 |
| 新建 `.eko` | **没有**,所以不涉及 `no_golden` 硬约束 |
| 运行 `build.bat` / 写 `interpreter/ekoc.exe` | **没有** |
| git 写操作 | **没有**(全程只读) |
| 新建文件 | 仅 `doc/b04-v5-ci-check-timing.md`(本文)+ 仓库外临时测量脚本 |
| `ekoc.exe` 跑前跑后 sha256 | 5 轮全部一致(§1.1) |

**测量过程中产生的仓库内写入**(均为 `build\` 下的产物,非源码):
`build\agent-ci\ci_check_report.txt`、`build\agent-diff\artifacts\*`。
后者由 `diff_backends.py` 自己写,`--limit` 也会覆盖,
所以本线**没有**用 `--limit` 做校准测量(会污染共享报告)。

### §8.1 三类结论的区分

**实测通过**(有命令和原始输出):

- `--quick` 热路径 3.2 s / 冷路径 220.1~237.2 s
- 全量热 222.1 s / 冷 458.1 s
- 两者退出码均为 2
- 慢的子命令是 `diff_backends.py`,进程树实拍到 `g++` 在编译
- 2.3~2.5 s/例 的单例成本(单独编译 + 整轮折算 + 四轮交叉)
- 全量门禁冷路径报「差分: 无有效数据」,`test_*.eko` 95 vs 有基线 75
- `no_golden` 42→43→42→44 的漂移
- `g++` 不在 PATH 时 native 秒失败且门禁假快(3.0 s / 95 例)

**只是分析**(读代码得出,未单独实验验证):

- `:598` 只赋文案不拦控制流,是冷路径必然跑差分的**代码层**根因
- `--quick` 无条件 `return 2`(`:710-731`)
- 门禁「热/冷」两条路径行为不同,根源是 `:599` 与
  `diff_backends.py:290` 的口径差

**改了但没验证**:无。本线没有修改任何代码。

**因环境缺失未能测**:

- `--strict` 退出码(未测;当前已恒为 2,测了也没有观测价值)
- 机器空闲时的耗时。本轮 16 条线并行,数字含资源竞争;
  **空载应更快**,所以 458 s 是上界而非典型值。