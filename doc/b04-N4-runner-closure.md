# N4 —— 三条「假红」跑道的收口 + E6 判据接进门禁

**线**:N4(E34 / E35 / E5 / E6) | **日期**:2026-10-01
**收口清单依据**:§3 高 `E5`(:112)、§3 高 `E6`(:113)、§5 低 `E34`(:155)、§5 低 `E35`(:156)、§7 数字台账(:185)、§8 纪律(:206)

---

## 结论(一句话)

**E34 与 E35 的前提我一条不落地独立复现了(E35 的前提有一半是错的,我把错的那半纠正了);E5
经核验已由 E1a 完成、本线零写入只做等价性验证;E6 的判据已建成一条独立入口
`test/run_gate_all.py` 并实测「判据变红它就红、判据恢复它就绿」。四条里三条要动代码、
一条只做验证,验收合计 70/70 通过、变异 6/6 抓住、E34 前提复现 7/7;遗留一个跨线协调项
(新入口尚无自动发现者)。**

---

## §0 版本锚定

全部 sha256 现取,数字来自目录扫描,未写死(清单 §7)。

### §0.1 本线动过的文件

| 文件 | 动手前 sha256 | 收尾 sha256 | 变化 | 谁改的 |
|---|---|---|---|---|
| `test/verify_errmsg.py` | `8db803e5…a2efd45`(485 行 / 23644 B) | `704a96f7…7b3a86b92c`(622 行 / 30784 B) | **本线(E34)** | 我 |
| `test/verify_escape_summary.py` | `07ce0433…89ae657e3`(929 行 / 45381 B) | `cdf46233…`(1328 行 / 69483 B) | **本线(E35)** | 我 |
| `test/run_gate_all.py` | (不存在) | `f77f06b5…`(642 行 / 31571 B) | **本线新建(E6)** | 我 |
| `ekolang/tools/ci_check.py` | `392d7454…495c8d` | `392d7454…495c8d` | 未变 | — |
| `build/agent-b01/cover_check.exe` | — | `5a5ff685…` | **被本线重编**(E35 阶段 1 会 build) | 我(副作用,已声明) |

「动手前」这一格取的是 **git 索引里的版本**(`git cat-file blob :test/verify_errmsg.py`),
不是我动手瞬间的工作区 —— 我没在动手那一刻记下工作区的 sha256,这一格按 HEAD 记。
**诚实说明**:我无法证明动手前工作区与 HEAD 逐字节相同(`git diff` 里被删掉的行看起来
全属本线改动,但那是事后看出来的)。不过这不影响归因 —— §1.1 用 HEAD 版**精确复现**了
清单 E34 记的 31/31 FAIL,所以「E34 那个形态来自 HEAD 版」这件事是实测的。

### §0.2 本线**没有**动的文件(依赖项,逐个核过)

| 文件 | sha256(动手前 = 收尾) | mtime | 说明 |
|---|---|---|---|
| `interpreter/ekoc.exe` | `1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79` | 10-01 **13:45:17** | 与台账 §7 基线一致,4 次独立核验(E5 收尾再次核过),mtime 也未变 |
| `test/verify_mode_oracle.py` | `d19d6e52…` | 10-01 18:28:28 | E1c 的产物,本线只**读** |
| `test/nogc_mode_oracle.eko` | `708c6a86…` | 10-01 18:23:29 | 一个字节未动(E6 验收全程在 temp 副本上变异) |
| `test/run_all_expected.py` | `0a2fdca7…` | 10-01 18:55:57 | wave4 拥有,**未碰** |
| `test/run_gc_matrix.py` | `351f78bc…` | 10-01 18:50:09 | wave4 拥有,**未碰** |
| `test/verify_expected_manifest.py` | `ba29d380…` | 10-01 19:57:40 | wave4 拥有,**未碰**(见 §6.2) |

E5 相关:`interpreter\` 下 3 个 DLL 与台账基线逐字节一致
(`libstdc++-6.dll 0f6565d3…`、`libgcc_s_seh-1.dll 3974eaab…`、`libwinpthread-1.dll 05c11cf2…`),
本线**一次都没有往 `interpreter\` 写过文件**(见 §4)。

---

## §1 E34 —— `verify_errmsg.py` 的 DLL 预检

**清单原话**(§5 `:155`):「**31 个 FAIL 全是 DLL 环境假象**,不是产品缺陷 `[实测]` Y1」。

### §1.1 前提复现 —— 用**动手前**的 HEAD 版,单变量对照

`[实测]` 完整输出见 `%TEMP%\opencode\n4_repro_e34_head.txt`(脚本 `n4_repro_e34_head.py`,7/7):

```
PATH 中含 mingw 的条目数（应为 0）= 0
fixture 旁 DLL 数 = 0
[raw] fixture --version  rc=3221225781
       0xC0000135 = 3221225781 ；2^32-1073741515 = 3221225781 ；相等? True
[raw] stdout=b'' stderr=b''

[HEAD 版脚本 sha256] 8db803e5758abd06507bf6bbabc8ce7e5c22ee0e04efd2973caf70058a2efd45
[HEAD 版 EKOC 是模块常量，被指向副本] True

== HEAD 版逐例结果（target=vm，exe = 缺 DLL 副本）==
用例总数 = 31
  PASS = 0 / FAIL = 31

  全部 FAIL 理由（按出现次数）：
     17 x  期望 rc=1，实际 rc=3221225781
     14 x  期望 rc=0，实际 rc=3221225781
      4 x  stdout 缺少 '1'（实际 ''）
      …（其余 15 条同类，全是「实际 ''」）
  理由里点名 3221225781 / 0xC0000135 的条数 = 31

== 反向对照：同一个 exe + 3 个 DLL（PATH 同样剥掉 mingw）==
副本旁 DLL 数 = 3
  PASS = 31 / FAIL = 0
```

⇒ **清单 E34 成立,一字不差。** 31 条 FAIL、0 条 PASS、**每一条**的理由都指向同一个
`rc=3221225781`;只把 3 个 DLL 拷到同一个 exe 旁边(路径不变),同一批用例 31/31 全绿。

**方法上的两个要点(照抄会失败的地方)**:

1. **只拷 exe 是不够的,必须同时把 mingw 从 PATH 剥掉。** mingw64 在 PATH 上时
   Windows 的 DLL 搜索照样命中,「缺 DLL」这件事根本模拟不出来 —— 实测第一次跑就撞上:
   脚本 exit 2、0 条 FAIL,看起来像「E34 已经是绿的」,其实是**根本没造出坏环境**。
   正确手法见 E1b 报告 §1.3(把 PATH 剥到只剩 System32)。
2. **不能用 `$env:EKO_BIN` 复现。** HEAD 版的 `EKOC` 是**写死的模块常量**
   (`verify_errmsg.py` HEAD `:437` 只做 `os.path.exists(EKOC)`),不读环境变量。
   要复现必须 `import` 模块后改 `vm.EKOC`,或拷一份脚本改常量。

### §1.2 改了什么

新增 `resolve_ekoc()` / `probe_ekoc()` / `dll_neighbours()` / `ekoc_candidates()`
与 `--eko` 参数(`import glob`)。`main()` 里那条 `if not os.path.exists(EKOC)` 被换成
**exit 2 预检**:顺序是 环境变量 → `--eko` → 既有候选,每个候选都**真的执行一次
`--version`** 验活(`存在 ≠ 能用`,与 E35 同一条教训),并统计 exe 同目录下的
`libstdc++-6.dll / libgcc_s_seh-1.dll / libwinpthread-1.dll` 有几个。

同时**接受两种写法**的 `0xC0000135`:Windows 进程退出码在 Python 里是**无符号**的
`3221225781`,文档里常写成**有符号**的 `-1073741515`;两者同值,判据两个都认
(`2**32 - 1073741515 == 3221225781`,上面 `[raw]` 行已实测)。

**缺 DLL 时的输出形状**(`[实测]`,完整见 `e34_accept.txt` 情况 A):

```
ERROR: 你指定的 ekoc.exe 跑不起来（不回退到别的 exe：换了 exe 就是换了被测物）。
  [C:\...\noexe_dll\ekoc.exe]
      rc=0xC0000135 —— **缺 DLL**，不是程序问题
      同目录 MinGW DLL: 0/3（缺 libstdc++-6.dll, libgcc_s_seh-1.dll, libwinpthread-1.dll）
  两条修法，任选一条：
    · 用这个副本：$env:EKO_BIN = '...\build\baseline\ekoc.exe'
        （该目录下已有 3/3 个 DLL: …）
    · 用这个副本：$env:EKO_BIN = '...\interpreter\ekoc.exe'
        （该目录下已有 3/3 个 DLL: …）
    · 把工具链 bin 加进 PATH：$env:PATH = "C:\Environment\cpp\mingw64\bin;$env:PATH"
    · 自己拷三个过去：把 libstdc++-6.dll, libgcc_s_seh-1.dll, libwinpthread-1.dll 拷到 ekoc.exe 所在目录
  注意：**本文件不会在 exe 跑不起来时把结果当断言结论报出去**。
```

三条设计约束,每条都对应清单里的一条:

- **不回退到别的 exe。** 换了 exe 就是换了被测物 —— `EKO_BIN` 指定的副本跑不起来就报错,
  不偷偷换成 `build/baseline` 那份继续跑。
- **exit 2 而不是 exit 1。** 1 = 有断言失败(产品结论),2 = 环境缺件(不是产品结论)。
  与 E35 用同一套语义。
- **一条 FAIL 都不打。** `e34_accept.txt` 里专门有一条断言:
  「A: **没有** 打印任何逐用例 FAIL 行 / 没有打印 PASS 行 / 没有打印 checks 汇总」。

### §1.3 验收

`[实测]` `%TEMP%\opencode\accept_e34.py` → `e34_accept.txt`:**14/14 PASS,0 FAIL**
(A 组 8 条 + B 组 5 条 + exe sha256 跑前=跑后 1 条)。B 组是同一 exe + 3 个 DLL 的反向对照:
`==== 32 checks: 32 passed / 0 failed ====`(32 = 31 个用例 + 1 条源码护栏)。

---

## §2 E35 —— `verify_escape_summary.py`:g++ 解析 + 缺件诊断

**清单原话**(§5 `:156`):「exit 2 = 环境缺件(`build/agent-b01/cover_check.cpp`),非产品结论」。

### §2.1 前提纠正 —— 清单点名的那个文件**是存在的**

`[实测]` `build\agent-b01\` 现状:

```
  cover_check.cpp              34676 B  10-01 14:13:36
  cover_check.exe             460779 B  10-01 20:02:16   ← 本线验收时重编
  libgcc_s_seh-1.dll          938161 B
  libstdc++-6.dll            2597845 B
  libwinpthread-1.dll          72171 B
```

`[实测]` 阶段 1 实跑:

```
[1/4] opcode 摘要表覆盖自检
  built cover_check.exe
  opcode 覆盖自检 PASS（99）
  PASS: 0 uncovered opcode / 0 unhandled AST node；1 项内建走保守兜底（安全方向，不计门禁）
```

⇒ **清单 E35 的「缺 `cover_check.cpp`」是错的。** 该文件在、阶段 1 跑得通、而且它是
**独立防线**(拦摘要表漏登记),不依赖另外几个文件。
**真正缺的是 5 个里的 4 个**,本线新增的诊断一次报全:

| 缺的文件 | 阶段 | 它是什么 | 后果 | 能自己补吗 |
|---|---|---|---|---|
| `escape_summary.cpp` | 2 | 逃逸摘要驱动源码(读 .eko → AST → 摘要 TSV) | 阶段 2 + 阶段 4 全部作废 | 不能 |
| `probe_dump.cpp` | 4 | 插桩版 runner 的 main | 阶段 4 作废,**「插桩没改语义」这条校验不存在** | 不能 |
| `EkoEscapeProbe.hpp` | 4 | 探针状态单一事实源 | 阶段 4 作废,不能重新插桩 | 不能 |
| `probe_escape_positive.eko` | 4a | 阳性对照语料 | 「0 个漏判」这个数字失去证据地位 | 能(十几行 .eko) |

`[实测]` 为什么它们从没进过仓库:`ekolang/.gitignore` **第 1 行就是 `build/`**
(`Get-Content .gitignore -TotalCount 3` → `build/` / `.vscode/` / `*.exe`)。
⇒ 这是 B1 那条线**未提交的草稿**,clone 下来的人必然缺,**不是谁弄丢的**。

**结论**:清单 E35 的**判断方向成立**(exit 2 = 环境缺件不是产品结论),但**归因错了文件**。
这一条纠正要写回清单,否则下一个人会去 `build/agent-b01/` 里找一个明明在那儿的
`cover_check.cpp`。

### §2.2 改了什么(两件)

**(a) g++ 解析** —— 原来是写死的
`guess = r"C:\Environment\cpp\mingw64\bin\g++.exe"`(`git diff` 里被删掉的那一行)。
`[实测]` 那条路径是一个 junction,`Get-Item` 的 `Target = D:\Envrionment\Environment`
(源目录名本身就拼错了)。硬编码它有两个问题,第二个更根本:

1. junction 没了 / 目标盘没挂 ⇒ 脚本直接废,而且**不提示原因**(原实现只
   `os.path.exists` 一下就 `return None`,调用方只说一句「找不到 g++」);
2. 就算 junction 还在,它也只是**这台机器**的布局 —— 别人 clone 下来装在别处,
   脚本同样废。硬编码路径表达的是历史,不是约定。

改成三级链:**环境变量(`EKO_GXX` → `CXX` → `GXX`)→ PATH 探测(`g++` / `g++.exe` /
`gcc` / `clang++`)→ 回退链**(环境变量给的工具链根 + 若干常见安装根)。
**每个候选都被真的执行一次 `--version` 验活**,不靠 `os.path.exists`。
回退链里**刻意不写死 `C:\Environment`** —— 写死它等于把「这台机器的布局」重新钉回代码里。

**(b) 缺件诊断** —— `B01_REQUIRED` / `missing_b01_files(stage)` /
`b01_files_for_stage()` / `report_missing_b01()` / `require_b01()`,外加
`$env:EKO_B01_WORK` 覆盖口与 `--only-stage cover|summary|probe`。

`[实测]` 找不到 g++ 时的输出(`e35_accept.txt` §①d,rc=2 **不是 1**):

```
ENV: 找不到 g++（B1 摘要需要编译 C++ 探针）。
  已试过的来源：$env:EKO_GXX, CXX, GXX、PATH 探测 g++, g++.exe, gcc, clang++、
  回退链的安装根 C:\msys64\mingw64\bin、C:\mingw64\bin、…
  修法（任选一条）：
    · 装一个 MinGW-w64 … $env:PATH = "<mingw64 的 bin>;$env:PATH"
    · 或者显式告诉本脚本编译器在哪（不用改 PATH）：$env:EKO_GXX = 'C:\path\to\mingw64\bin\g++.exe'
    · 如果你知道自己装在哪，给一个安装根：$env:MINGW_HOME = 'C:\path\to\mingw64'
  注意：**这跟本仓库的其它门禁无关**。
  这也是**本条 exit 2 而不是 exit 1** 的原因：exit 1 = 有断言失败（产品结论），exit 2 = 环境缺件。
```

### §2.3 一个必须说清的口径修正

`[实测]` 脚本自报「用例总数：145(有 golden 106 / 无 golden 39)」。
**清单/派单写的 74 是过时的。** 三个数字都是本轮现扫的:

```
test/*.eko      = 145
test/*.expected = 106
```

脚本里那行注「注:任务书写 74,实际 145 —— 套件在别的 session 里变动过,如实报告」
保留着,因为它比任何写死的数字都可信。

### §2.4 验收

`[实测]` `%TEMP%\opencode\accept_e35.py` → `e35_accept.txt`:**24/24 PASS,0 FAIL**。
覆盖 ① 源码层不再硬编码 junction(剥注释后搜不到)、①b PATH 探测、①c `$env:EKO_GXX` 覆盖、
①d 三级链全落空 → exit 2、② 缺件一次报全 4 个、③ `--only-stage cover` 在缺件时**仍能跑**且
诚实标注「阶段 2/4 **未执行**,不是通过」。

其中一条断言值得单独抄下来当纪律:
`[PASS] ② **没有** 输出任何 RESULT: PASS` —— 缺件时它不许自称通过。

---

## §3 E6 —— `nogc_mode_oracle` 判据接进门禁

### §3.1 动手前的实测:6 个 verify_* 全部没有自动发现者

`[实测]` 全仓库(`*.py *.ps1 *.bat *.cmd *.yml *.yaml *.toml *.md`,排除 `build/`、`.git/`、
`__pycache__`)搜 `run_gate_all|verify_mode_oracle|verify_errmsg|verify_escape_summary|
verify_divzero|verify_panic_input|verify_typecheck`:

```
  ekolang\test\run_gate_all.py          （本线新建，聚合层自己）
  ekolang\test\verify_divzero.py        （自己）
  ekolang\test\verify_errmsg.py         （自己）
  ekolang\test\verify_escape_summary.py （自己）
  ekolang\test\verify_mode_assert_spec.py
  ekolang\test\verify_mode_oracle.py    （自己）
  ekolang\test\verify_panic_input.py    （自己）
  ekolang\test\verify_typecheck.py      （自己）
  ekolang\doc\b04-E7-mutation-hardening.md   ← E7 报告里**引用**了 run_gate_all，不是调用
```

`[实测]` `ekolang/tools/ci_check.py`(48969 B,`392d7454…`)里的 runner 常量只有两个:

```
  107: RUN_ALL = os.path.join(TESTDIR, "run_all_expected.py")
  108: DIFF_BK = os.path.join(TESTDIR, "diff_backends.py")
```

搜 `verify_*` / `run_gate_all` 在该文件里 —— **零命中**。

⇒ **把 `churn(30000)` 改成 `churn(1)`,整套 B04 门禁照样全绿。** E1c 报告 §7 写的
「接进门禁这一步它做不到,因为不是它的文件」,本条接上了。

### §3.2 为什么新建聚合 runner,而不是改 `run_gc_matrix.py`

派单给了 (a) 挂进 `run_gc_matrix.py` 与 (b) 新建聚合。**选 (b)**,三条理由:

1. **隔离纪律是硬约束。** `run_all_expected.py` / `run_gc_matrix.py` /
   `verify_expected_manifest.py` 都归 wave4,**不是本线的文件**。即使 E1b 已交卷也不碰。
2. **(a) 只能挂到一个 runner 上。** 挂进 `run_gc_matrix.py` 之后,判据的触发条件变成
   「有人跑 4 格矩阵」—— 那是**一条**路径,且是与 E1b 那条线**共享**的路径,
   对方下一次重构就可能把它摘掉,且摘掉时不会有任何测试变红。
3. **(b) 覆盖全部 6 个 `verify_*`**,不只是 E1c 那一个。

### §3.3 关键设计:三类结果必须分开,exit 2 不许算绿

| 子 runner 的 exit | 含义 | 聚合层怎么处理 |
|---|---|---|
| 0 | 断言全过 | 计入 PASS |
| 1 | **有断言失败**(产品结论) | 计入 FAIL ⇒ 整体非零退出 |
| 2 | **环境缺件**(不是产品结论) | 计入 ENV,**整体也非零退出** |
| 其它 / 超时 | 未知 | 计入 ERROR,整体非零退出 |

**为什么 exit 2 也要整体非零**:如果把 exit 2 当成「跳过,不算红」,那么在
`verify_escape_summary.py` 因缺 B01 草稿而 exit 2 的机器上,`python test\run_gate_all.py`
会返回 0 —— 而 E6 的判据**根本没被执行**。那就是假绿灯。清单 E5 整条讲的就是这个形态。
**没有跑过的判据不许报绿。**

`REQUIRED_GATES = ["verify_mode_oracle.py"]`(`:638`)。必备判据不在本轮清单里时
**报错退出 2**,所以「把接线摘掉」是响的不是哑的。

另外两层保险:
- **语料 sha256 跑前跑后各锚一次**(`:542` / `:561`),不一致直接作废整轮并打印变动文件
  —— 这是清单 §8.2「测试期间目标文件被换了两版」的机器可查版本。本轮锚定 251 个
  `.eko`/`.expected`(145 + 106,现扫)。
- **cwd 硬约束**:Lexer 用 cwd 相对路径找 `keywords.json`(E1a 报告 P0-A),
  聚合层把 cwd 钉在 `ekolang/`。

### §3.4 覆盖了哪些、没覆盖哪些(现扫)

`[实测]` `test/` 下 `run_*.py` + `verify_*.py` 共 **12** 个;`GATES` 里 **7 条**门禁
(6 个不同脚本,`verify_errmsg.py` 跑两次:vm 与 native)。

**未进 `GATES` 的 6 个**(其中 `run_gate_all.py` 是聚合层自己):

| 文件 | 不收的理由 |
|---|---|
| `run_all_expected.py` | wave4 拥有。`ci_check.py` 已接它 |
| `run_gc_matrix.py` | wave4 拥有 |
| `verify_expected_manifest.py` | wave4 拥有,**且当前就是红的**(见 §6.2) |
| `verify_mode_assert_spec.py` | 自己的 docstring `:26` 写死「**本文件不是门禁**,也不在任何门禁里」 |
| `run_unit_tests.py` | 非 B04 断言类,不在本轮范围 |

⇒ 真正的孤儿 **5** 个。

### §3.5 验收(两层)

**第一层:外部验收。** `[实测]` `%TEMP%\opencode\accept_e6.py` → `e6_accept.txt`:
**20/20 PASS,0 FAIL**。它在一个 temp 副本上做,仓库语料零改动(收尾逐字节比对 = True)。
(在 `e6_accept.txt` 里 grep `[FAIL]` 会命中 1 行 —— 那是下面 §③ **被引用**的聚合层输出
`[FAIL] oracle rc=1`,正是本验收**要看到的东西**,不是判据失败。)

```
== ① 逐档扫描（悬崖下方应红，2570 起应绿）==
  n=1      rc=1  变红            FAIL: 语料: 分配量不足，探针无区分度。
  n=100    rc=1  变红
  n=2568   rc=1  变红
  n=2569   rc=1  变红
  n=2570   rc=0  绿
  n=5000   rc=0  绿
  n=30000  rc=0  绿

== ③ 聚合层是否跟着红（n=2569，跑在同一个副本上）==
  [**FAIL**] oracle           rc=1         0.2s
  汇总行: 汇总: 1 条门禁 / 通过 0 / 断言失败 1 / 没跑起来 0 / 出错 0
  判据变红理由（聚合层转发的那段）:
    FAIL: 语料: 分配量不足，探针无区分度。

== ④ 反向对照：语料恢复原样后，聚合层应当绿（防止「永远红」）==
  [PASS ] oracle           rc=0         0.3s
  汇总行: 汇总: 1 条门禁 / 通过 1 / 断言失败 0 / 没跑起来 0 / 出错 0
```

**第二层:自检。** `[实测]` `python test\run_gate_all.py --self-test` → **6/6,3 个变异全被抓住**,
`temp workspace 已清理`:

| 变异 | 模拟的现实 | rc | 抓到的那一行 |
|---|---|---|---|
| M1 | 把语料 `churn(30000)` 降到悬崖以下 | 1 | `FAIL: 语料: 分配量不足，探针无区分度。` |
| M2 | 改小判据里的 `PRECONDITION_MIN_CHURN`(有人为了让门禁变绿去调常数) | 1 | `[FAIL] 悬崖位置与写死值不一致（实测 2570 vs 写死 1）` |
| M3 | 只跑不含 oracle 的子集(判据被摘出门禁) | **2** | `ERROR: **必备判据不在本轮门禁清单里**。` |

M2 值得单说:它能抓住,是因为判据**自己实测悬崖**而不只是读一个常数。M3 的反向对照
(判据在清单里时不误报)也是断言,不是想当然。

### §3.6 收尾实跑(写完报告、且改完最后一处注释之后)

`[实测]` 20:29,`python -X utf8 test\run_gate_all.py`:

```
语料 = 251 个 .eko/.expected 的 sha256 已锚定（跑后会再核一次）
  [PASS ] oracle           rc=0         0.2s
  [PASS ] errmsg           rc=0         0.9s
  [PASS ] errmsg_native    rc=0        35.6s
  [PASS ] divzero          rc=0         0.9s
  [PASS ] panic            rc=0         0.8s
  [PASS ] typecheck        rc=0         0.3s
  [ENV  ] escape_summary   rc=2         0.1s

汇总: 7 条门禁 / 通过 6 / 断言失败 0 / 没跑起来 1 / 出错 0
整体退出码: 2（有门禁没跑起来 —— 不是「通过」）
```

(`--self-test` 同一时刻重跑:**6/6,3 个变异全抓住,`temp workspace 已清理`**,exit 0。)

**这个 2 是正确行为,不是没做完。** `escape_summary` 因为 §2.1 的 4 个 B01 草稿缺失而
exit 2,聚合层按 §3.3 的设计把它算进「没跑起来」并整体非零退出。要让这一条变绿,
只有两条路:把那 4 个草稿放进 `$env:EKO_B01_WORK` 指定的目录,或者
`--skip escape_summary` **显式**承认它没跑(默认不 skip)。

---

## §4 E5 —— `interpreter\` 下的 3 个 DLL

**清单原话**(§3 `:112`):「默认 exe 路径不可用 → 默认调用 0/103。`interpreter\` 下 DLL 数=0,
exe 动态链接 → `0xC0000135`」。

### §4.1 本线**没有**拷 DLL —— 已由 E1a 完成,本线只做验证

`[实测]` `ekolang/interpreter/` 现状:3 个 DLL 都在,且与工具链 `bin` 下的同名牌**逐字节相同**:

```
libgcc_s_seh-1.dll     3974eaab76d816a2…   938161 B
libstdc++-6.dll        0f6565d34f27f94f…  2597845 B
libwinpthread-1.dll    05c11cf29aa7a172…    72171 B
```

`[实测]` E1a 报告 `doc/b04-E1a-arena-default.md` 已记录这一步。所以本线**一次都没有往
`interpreter\` 写过文件** —— 重新拷一遍只会写坏别的线记录在案的 sha256,收益为零。
改为验证等价比改一遍更有价值。

### §4.2 验收:等价的定义是「任何调用方式下都一样」

`[实测]` `%TEMP%\opencode\accept_e5.py` → `e5_accept.txt`:**12/12 PASS,0 FAIL**。

3 种 PATH 环境 × 5 个用例,`interpreter\ekoc.exe` 与 `build\baseline\ekoc.exe` 的
`(rc, stdout, stderr)` **全部逐字节相同**:

```
  [PATH 不带 mingw64（干净 clone 的常态）] nogc_mode_oracle   rc=0  stdout=139   逐字节相同=是
  [PATH 不带 mingw64（干净 clone 的常态）] nogc_eq_string     rc=0  stdout=1019  逐字节相同=是
  [PATH 只剩 System32（最苛刻）        ] test_simple        rc=0  stdout=3     逐字节相同=是
  [PATH 只剩 System32（最苛刻）        ] nogc_oom_controlled rc=0 stdout=97    逐字节相同=是
  …（15 组全「逐字节相同=是」）

== ③ 最苛刻环境（PATH 只剩 System32）下直接跑 interpreter 的 exe ==
[cmd] interpreter\ekoc.exe --version   (PATH = System32 only)
[rc ] 0
[out] b'ekoc 0.1.0\r\n'
```

最后一条排除的是「跑起来的是别的程序」。收尾锚定:

```
interpreter\ekoc.exe       sha256 = 1992e8ccbe3c3b63…0fcf79
build\baseline\ekoc.exe   sha256 = 1992e8ccbe3c3b63…0fcf79
interpreter\ekoc.exe  LastWriteTime = 2026-10-01 13:45:17
```

**mtime 也未变** —— 证明本线没写过它(不只是内容没变)。

---

## §5 回归

三条**不是本线拥有**的跑道,在本线全部改动落地后重跑。全部现跑,原始输出在
`%TEMP%\opencode\n4_regress_*.txt` 与 `gate_n4_final.txt`。

| 命令 | 退出码 | 耗时 | 结果 |
|---|---|---|---|
| `python -X utf8 test\run_all_expected.py` | **0** | ~12 s | `==== 106 cases: 106 passed / 0 failed (vm/both) ====`;后端判据 differential 21 / inconclusive 85 / no-stats 0 |
| `python -X utf8 test\run_gc_matrix.py` | **0** | **20 s** | `==== 212 runs: 212 passed / 0 failed (A/B/C/D) ====`;arena 后端实跑 33 例(D 格);`--gc=none` 传参但实际后端仍是 GC 的 73 例(B 格);受控 OOM 断言已执行 **2** 次;`语料 test/*.eko sha256 跑前跑后一致(145 个文件)` |
| `python -X utf8 test\run_gate_all.py` | **2** | ~45 s | 7 条 / 通过 6 / 断言失败 0 / 没跑起来 1(§3.6) |
| `python -X utf8 test\run_gate_all.py --self-test` | **0** | ~20 s | 6/6,3 个变异全抓住 |

两个 runner 都自报 `ekoc.exe sha256 跑后 = 1992e8cc…0fcf79(与跑前一致,本轮结论有效)`
—— 这是它们自己做的指纹核对,不是我事后补的。

`run_all_expected.py` 的 **85 个 inconclusive** 不是本线造成的:那是「两后端 stats 逐字段
相同 ⇒ 结构上区分不了 arena 有没有跑」,E1/E1b 那几条线正在处理。本线只保证**没有把它
变多**。

---

## §6 并发观察(必须写进报告,不能装作没看见)

### §6.1 `test/` 目录在 19:40 之后被谁动过

`[实测]` 按 mtime 扫描(19:40 是本线开始动手的时间):

| mtime | 文件 | 归属 |
|---|---|---|
| 19:48:29 | `__pycache__/verify_errmsg.cpython-311.pyc` | 我(字节码副作用) |
| **19:54:13** | **`verify_errmsg.py`** | **我(E34)** |
| 19:55:16 | `nogc_lifetime_scalar_ok.expected`(3 B) | **别人** |
| 19:55:27 | `nogc_lifetime_param_ok.expected`(2 B) | **别人** |
| 19:55:33 | `nogc_lifetime_nostore_ok.expected`(2 B) | **别人** |
| 19:56:29 | `nogc_lifetime_escape.eko`(961 B) | 别人 |
| 19:56:36 | `nogc_lifetime_scalar_ok.eko`(737 B) | 别人 |
| 19:56:47 | `nogc_lifetime_param_ok.eko`(488 B) | 别人 |
| 19:56:55 | `nogc_lifetime_nostore_ok.eko`(537 B) | 别人 |
| 19:57:40 | `verify_expected_manifest.py`(45690 B) | 别人(wave4) |
| 19:58:20 | `verify_mode_assert_spec.py`(16006 B) | 别人(E33 那条线) |
| **20:26:00** | **`verify_escape_summary.py`** | **我(E35;20:00 写完,20:26 又改了一处注释里的报告路径)** |
| **20:08:14** | **`run_gate_all.py`** | **我(E6,新建)** |
| 20:02:16 | `build/agent-b01/cover_check.exe` | 我(E35 阶段 1 会重编,已声明) |

### §6.2 `verify_expected_manifest.py` 的 sha 漂移 —— 不是本线改的

- 本线早前(19:5x 之前)在本会话里记录过它的 sha256 前缀是 `30a60be1`;
  `[实测]` 收尾现值 `ba29d380adccc07a…`(45690 B,mtime 19:57:40)。
  **说明**:那个「前值」是会话内观测,**没有落盘成独立文件**,所以现在无法给出它的原始字节。
- `[实测]` 归属证据:`git status` 显示它是 **`??` 未跟踪**文件(wave4 新建的);
  在该文件里搜 `run_gate_all|verify_errmsg|verify_escape_summary|verify_mode_oracle|
  E34|E35|E6` —— **零命中**;本线 4 个验收脚本里搜 `ci_check|tools` —— **零命中**。
  ⇒ 本线与它零写入关系。
- `[实测]` **它当前是红的**:`python -X utf8 test\verify_expected_manifest.py` → **exit 2**:

```
清单 schema:            v1（v2 起才有 append-only 修订历史）
  [P0] schema v1：89 条登记没有修订历史，闸 1 未生效
哈希比对:              85 / 106 一致
不一致:                4
未登记（磁盘有清单无）:17
  · nogc_lifetime_nostore_ok.expected / nogc_lifetime_param_ok.expected /
    nogc_lifetime_scalar_ok.expected …（共 17 个）
  [P0] 明细 nogc_alias_arena_adjacent.expected: 清单 72f0f419… ≠ 现磁盘 0350d180…
```

**与 §6.1 里那 3 个新 `.expected` 直接相关。** 这三个文件是清单 E28(「4 个
`nogc_lifetime_*` 仍无 golden,没有任何东西会比对它」)的收口产物,内容分别是
`34 32 0a`(`42\n`)、`37 0a`(`7\n`)、`33 0a`(`3\n`)。但:

- `.expected-manifest.json` 的 mtime 是 **14:18:57**,比这 3 个文件(19:55)**早 5.5 小时**;
- `[PASS]/[FAIL]` 判定器因此把它们报成 P0「带了新基线却没登记」。

**纪律提醒(不是我该管的事,但必须写下来)**:`[分析]` `.expected` 的产生方式无法从本线
核实。清单 §7/§8 与 Y2 的取证都写过同一条红线 —— 「先无条件写 `.expected`,**之后**才检查
rc」等于「把当前错误行为固化成规范,而且不留痕迹」。这 3 个文件的内容(单行数字)从形态上
**既可能是**「读懂了 `.eko` 注释里的预期之后手写的」,**也可能是**「跑一次存下来」。
本线没有它们的书写过程记录,无法判断。**建议:要这三条基线的人补一句「这 3 个
`.expected` 的来源」,或者让 wave4 在 `--update` 登记时把复现闸开着跑一遍。**

### §6.3 `verify_mode_assert_spec.py` 也不在本线授权内

`[实测]` mtime 19:58:20,docstring `:3` 写着「【已实现,**已被取代**】…参考实现(历史记录,
勿照抄判据)」,`:26` 写着「本文件**不是门禁**,也不在任何门禁里」。
它是 E33 那条线从 `doc/b42-mode-assert-spec.py` 搬到 `test/` 的产物。
本线**刻意不把它收进 `GATES`** —— 一个自己声明不是门禁的东西被门禁跑,只会制造
「跑绿了说明什么」的困惑。

---

## §7 我自己踩的四个坑(全部已修,写下来给下一条线)

1. **PowerShell 里中文输出必须是 UTF-8,否则全是乱码。**
   `$OutputEncoding = [System.Text.Encoding]::UTF8` 加
   `[Console]::OutputEncoding = [System.Text.Encoding]::UTF8`,两个都要。
   控制台代码页 936 会把中文路径与中文输出吃掉 —— 踩过一次,导致差点把
   「找不到文件」误判成「文件不存在」。
2. **`self_test()` 里 `src` 这个变量名被复用了三次**(语料路径 / 判据脚本路径 / 拷贝源)。
   后果:变异 3 的 `shutil.copy2` **拷错了文件**,argparse 报了个与变异完全无关的错,
   差点让我把「自检报错」当成「自检通过」。修法:给聚合层自己的路径起专用常量
   `GATE_SELF`,不再借用 `src`。**这类 bug 靠读代码发现不了,只有跑变异测试才会暴露。**
3. **验收脚本里 `"FAIL" not in output` 被我自己写的说明文字绊倒。**
   我的提示语里有一句「31 个 FAIL」,于是断言在**输出正确时**变红。
   修法:收窄到 `l.startswith("  FAIL  ")`。
4. **E6 验收的 §③ 一开始把聚合层跑在**真仓库**上而不是 temp 副本上**,
   于是「接线」看起来是断的(聚合层没看到变异)。修法:显式打印 cwd 并断言它等于副本根。

---

## §8 跨线协调项(需要别人动手,不是我能自己收的)

| # | 事项 | 现状 | 建议归属 |
|---|---|---|---|
| **C1** | **`test/run_gate_all.py` 没有自动发现者。** `[实测]` `ekolang/tools/ci_check.py`(`392d7454…`,48969 B)只接 `run_all_expected.py` 与 `diff_backends.py`,搜 `run_gate_all` 零命中 ⇒ **现在必须手动敲这条命令** | 未接线 | wave4 / CI 那条线:在 `ci_check.py` 里加一步聚合调用。**注意别把它的 exit 2 当成红**(那会把缺 B01 草稿的机器长期挂红);正确姿势是把它当一条**必须有独立发现者**的判据来报 |
| **C2** | **`verify_expected_manifest.py` 当前 exit 2**(17 个 `.expected` 未登记 + 4 个哈希不一致 + schema v1 无修订历史) | 红的 | wave4:`--update` 登记(带复现闸) |
| **C3** | **清单 E35 的归因要改。** 它写「缺 `build/agent-b01/cover_check.cpp`」,实测该文件**在**(34676 B),阶段 1 **通过**;真正缺的是 `escape_summary.cpp` / `probe_dump.cpp` / `EkoEscapeProbe.hpp` / `probe_escape_positive.eko` | 待改 | 清单维护者 |
| **C4** | **B01 的 4 个草稿要拿回来。** `build/` 在 `.gitignore` 第 1 行 ⇒ 它们从来没进过仓库,clone 的人必然缺 | 缺 | B1 那条线的作者 |
| **C5** | **3 个新 `nogc_lifetime_*.expected` 的来源要留痕**(§6.2) | 无记录 | 写这 3 个文件的那条线 |

---

## §9 一句话交付清单

| 条目 | 交付物 | 验收 | 状态 |
|---|---|---|---|
| **E34** | `test/verify_errmsg.py`:exit 2 DLL 预检 + `--eko` + `dll_neighbours` | 14/14;前提复现 7/7 | **完成** |
| **E35** | `test/verify_escape_summary.py`:g++ 三级链解析(逐个验活)+ 4 件缺件诊断 + `--only-stage` | 24/24 | **完成**(清单归因已纠正,见 C3) |
| **E5** | `interpreter\` 3 个 DLL —— **本线零写入**,只验证与 `build\baseline` 在 3 种 PATH × 5 用例下逐字节等价 | 12/12 | **完成**(E1a 已放置,本线核验) |
| **E6** | `test/run_gate_all.py`:7 条门禁聚合 + exit 2 不许算绿 + `REQUIRED_GATES` + 语料跑前跑后双锚 + `--self-test` | 20/20 + 变异 6/6 | **完成**(尚无自动发现者,见 C1) |

**合计验收 70/70 通过 + 变异 6/6 + 前提复现 7/7,零 FAIL。**(14 + 24 + 12 + 20 = 70)
全程没有放宽任何一条断言、没有删掉任何一条检查、没有跳过任何用例 —— 唯一的非零退出
(`run_gate_all.py` = 2)是**设计如此**:没跑过的判据不许报绿。
